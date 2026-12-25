#ifndef ACHERON_WORLD_SHADING_HLSLI
#define ACHERON_WORLD_SHADING_HLSLI
// =====================================================================================
// Shared surface shading used by the forward pass (pixel shader) and the visibility-
// buffer material resolve (compute shader): metal/roughness PBR (GGX + Smith-correlated +
// Schlick, Lambert diffuse), cascaded sun shadows with PCF, clustered point/spot lights,
// hemispheric sky ambient, distance fog and the debug views.
// Texture sampling always uses explicit gradients so both paths share one code path.
// =====================================================================================
#include "TextureStreaming.hlsli"
#include "VsmCommon.hlsli"
#include "DdgiCommon.hlsli"
#include "ReStirCommon.hlsli"
#include "ReflectCommon.hlsli"
#include "AreaLights.hlsli"
#include "GroundDeform.hlsli"
#include "TerrainVt.hlsli"
#include "Weather.hlsli"
#include "HexTiling.hlsli"

static const float kPi = 3.14159265;

static float s_FurCover = 1.0;   // T13.3: share of the light that reaches skin under fur

struct SurfaceInput
{
    float3 worldPos;
    float3 normal;      // interpolated vertex normal (world space, any length)
    float4 tangent;     // xyz world-space tangent, w handedness
    float2 uv;
    float2 uvDdx;       // screen-space UV derivatives (for texture LOD / anisotropy)
    float2 uvDdy;
    float2 pixel;       // render-resolution pixel position
    float2 velocity;    // for the motion-vector debug view
    uint material;
    uint debugId;       // meshlet / triangle id for the meshlet debug view
    uint lod;           // selected mesh LOD (debug view)
    bool frontFace;
    float3 faceNormal;  // T9.2: world-space triangle normal facing the camera (the interpolated normal can point away from the real face)
    uint instFlags;     // Instance.flags (T8.4: bit8 translucent, bit9 dynamic = decal mask); bit31: no traced reflections (grass, never set on an instance)
    bool baked;         // T10.6: an impostor; bakedColor (rgb, a = roughness) and bakedMetallic replace the material's values and textures
    float4 bakedColor;
    float bakedMetallic;
    bool terrain;       // T11.1: large terrain; layer weights and pixel footprint (m) replace the splat texture
    float4 terrainSplat;
    float footprint;
    float2 terrainDdx;  // T11.2: screen derivatives of the position's xz (m)
    float2 terrainDdy;
    float3 normalDdx;   // T17.2: screen-space derivatives of the interpolated shading normal (world space, per pixel)
    float3 normalDdy;   //        (0 = none known: no geometric antialiasing for this pixel)
    float3 toRest;      // from worldPos to where the point is without wind (0 but for plants): virtual shadow maps hold plants at rest
};

// ---- T17.2: geometric specular antialiasing ----------------------------------------------
// A pixel covers an area, not a point. Where the shading normal turns quickly across one
// pixel - silhouettes, high curvature, fine normal-map detail at distance - a narrow GGX
// lobe only samples a part of the normal distribution the pixel integrates, so isolated
// bright pixels appear and they change from frame to frame under motion or TAA jitter
// ("sparkle"; Kaplanyan, Hill, Patney & Lefohn 2016, "Filtering Distributions of Normals for
// Shading Antialiasing"; Tokuyoshi & Kaplanyan 2019, "Improved Geometric Specular
// Antialiasing"). For a unit normal the variance over the pixel is the mean squared
// deviation, estimated from its screen-space derivatives with the box-filter fit
//     sigma2 = 0.25 * (|dndx|^2 + |dndy|^2).
// The GGX NDF is a slope distribution whose scale is alpha (= roughness^2 in D_GGX), so
// convolving it with the normal distribution widens the scale to
//     alpha' = sqrt(alpha^2 + 2 * sigma2)   <=>   alpha'^2 = alpha^2 + 2 * sigma2,
// i.e. it works on alpha squared. The added term is capped at 0.18 (the usual upper limit)
// so a silhouette does not jump straight from mirror to fully rough. sigma2 = 0 leaves a
// smooth flat surface bit-exactly as it was.
float SpecularAaRoughnessFromVariance(float variance, float roughness)
{
    if (variance <= 0.0) return roughness;
    const float a  = roughness * roughness;  // GGX alpha, the width D_GGX takes
    const float a2 = a * a;                  // alpha squared: the slope-space scale of the NDF
    return sqrt(sqrt(min(a2 + min(2.0 * variance, 0.18), 1.0)));
}
// dndx, dndy: screen-space derivatives of the interpolated normal (world space, per pixel).

// normal: the interpolated normal before it is normalised. Scaled objects and interpolation change its length; only the
// part of the derivative that turns the normal counts, for unit length.
float SpecularAaVariance(float3 normal, float3 dndx, float3 dndy)
{
    const float inv2 = 1.0 / max(dot(normal, normal), 1e-12);
    const float along = dot(normal, dndx), along2 = dot(normal, dndy);
    return 0.25 * inv2 * max(dot(dndx, dndx) + dot(dndy, dndy) - (along * along + along2 * along2) * inv2, 0.0);
}

float D_GGX(float nh, float a)
{
    const float a2 = a * a;
    const float d = nh * nh * (a2 - 1.0) + 1.0;
    return a2 / (kPi * d * d);
}

float V_SmithCorrelated(float nv, float nl, float a)
{
    const float a2 = a * a;
    const float gv = nl * sqrt(nv * nv * (1.0 - a2) + a2);
    const float gl = nv * sqrt(nl * nl * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-5);
}

float3 F_Schlick(float3 f0, float vh)
{
    return f0 + (1.0 - f0) * pow(1.0 - vh, 5.0);
}

float3 Brdf(float3 n, float3 v, float3 l, float3 albedo, float3 f0, float metallic, float roughness)
{
    const float3 h = normalize(v + l);
    const float nl = saturate(dot(n, l));
    const float nv = max(dot(n, v), 1e-4);
    const float nh = saturate(dot(n, h));
    const float vh = saturate(dot(v, h));
    const float a = roughness * roughness;
    const float3 F = F_Schlick(f0, vh);
    const float3 spec = D_GGX(nh, a) * V_SmithCorrelated(nv, nl, a) * F;
    const float3 diff = (1.0 - F) * (1.0 - metallic) * albedo / kPi;
    return (diff + spec) * nl;
}

// ---- Extended BRDF lobes (Phase 8, T8.1) -----------------------------------------------
// References:
//   ClearCoat   : Burley 2012 (Disney BSDF), Lagarde & de Rousiers 2014 (Frostbite)
//   Cloth/Sheen : Estevez & Kulla 2017 ("Production Friendly Microfacet Sheen BRDF")
//                 with Charlie NDF + Ashikhmin 2007 visibility & directional-albedo conservation
//   Anisotropic : Burley 2012 / Heitz 2014 (JCGT, height-correlated anisotropic Smith GGX)
//   Subsurface / TwoSidedFoliage : energy-conserving wrapped diffuse + backlit transmission

float D_Charlie(float nh, float alpha)
{
    const float invAlpha = rcp(max(alpha, 0.05));
    const float cos2h = nh * nh;
    const float sin2h = max(1.0 - cos2h, 0.0078125);
    return (2.0 + invAlpha) * pow(sin2h, invAlpha * 0.5) / (2.0 * kPi);
}

float V_Ashikhmin(float nv, float nl)
{
    return rcp(max(4.0 * (nl + nv - nl * nv), 1e-5));
}

// Analytic upper-bound fit to the directional albedo of D_Charlie * V_Ashikhmin for
// alpha in [0.20, 1.0]. Used to attenuate the base diffuse layer so white-furnace <= 1.0.
float SheenAlbedo(float nv, float alpha)
{
    const float b = 0.16 * alpha;
    const float peak = 0.54 + 0.60 / (0.55 + 2.4 * alpha);
    const float p = 0.78 + 0.40 / (0.25 + alpha);
    return saturate(b + (peak - b) * pow(saturate(1.0 - nv), p));
}

float D_GGX_Aniso(float nh, float th, float bh, float at, float ab)
{
    const float a2 = at * ab;
    const float3 d = float3(ab * th, at * bh, a2 * nh);
    const float d2 = dot(d, d);
    const float b2 = a2 / max(d2, 1e-8);
    return a2 * b2 * b2 / kPi;
}

float V_SmithCorrelated_Aniso(float at, float ab, float tv, float bv, float tl, float bl, float nv, float nl)
{
    const float lambdaV = nl * length(float3(at * tv, ab * bv, nv));
    const float lambdaL = nv * length(float3(at * tl, ab * bl, nl));
    return 0.5 / max(lambdaV + lambdaL, 1e-5);
}

void BuildAnisoFrame(float3 n, float4 tangent, float rotationTurns, out float3 anisoT, out float3 anisoB)
{
    float3 T = tangent.xyz - n * dot(n, tangent.xyz);
    const float tLen2 = dot(T, T);
    if (tLen2 > 1e-6) T *= rsqrt(tLen2);
    else T = normalize(abs(n.y) < 0.99 ? cross(float3(0.0, 1.0, 0.0), n) : cross(float3(1.0, 0.0, 0.0), n));
    const float3 B = cross(n, T) * (tangent.w < 0.0 ? -1.0 : 1.0);
    const float ang = rotationTurns * (2.0 * kPi);
    float sinA, cosA;
    sincos(ang, sinA, cosA);
    anisoT = T * cosA + B * sinA;
    anisoB = -T * sinA + B * cosA;
}

float3 BrdfClearCoat(float3 n, float3 v, float3 l, float3 albedo, float3 f0, float metallic, float roughness,
                     float clearCoat, float clearCoatRoughness)
{
    const float nl = saturate(dot(n, l));
    if (nl <= 0.0) return 0.0;
    const float3 h = normalize(v + l);
    const float nv = max(dot(n, v), 1e-4);
    const float nh = saturate(dot(n, h));
    const float vh = saturate(dot(v, h));

    const float a = roughness * roughness;
    const float3 F = F_Schlick(f0, vh);
    const float3 baseSpec = D_GGX(nh, a) * V_SmithCorrelated(nv, nl, a) * F;
    const float3 baseDiff = (1.0 - F) * (1.0 - metallic) * albedo / kPi;

    const float c = saturate(clearCoat);
    const float rc = clamp(clearCoatRoughness, 0.03, 1.0);
    const float ac = rc * rc;
    const float FcVh = F_Schlick(0.04.xxx, vh).x * c;
    const float FcNv = F_Schlick(0.04.xxx, nv).x * c;
    // Attenuate base by max(Fc(v.h), Fc(n.v)) so smooth coat over diffuse base never exceeds 100% at grazing angles.
    const float coatAtten = 1.0 - max(FcVh, FcNv);
    const float coatSpec = D_GGX(nh, ac) * V_SmithCorrelated(nv, nl, ac) * FcVh;
    return ((baseDiff + baseSpec) * coatAtten + coatSpec.xxx) * nl;
}

float3 BrdfCloth(float3 n, float3 v, float3 l, float3 albedo, float metallic, float3 sheenColor, float sheenRoughness)
{
    const float nl = saturate(dot(n, l));
    if (nl <= 0.0) return 0.0;
    const float3 h = normalize(v + l);
    const float nv = max(dot(n, v), 1e-4);
    const float nh = saturate(dot(n, h));

    const float sr = saturate(sheenRoughness);
    const float alphaS = lerp(0.20, 1.0, sr * sr);
    const float3 sc = saturate(sheenColor);
    const float sheenMax = max(sc.r, max(sc.g, sc.b));
    const float diffScale = 1.0 - sheenMax * SheenAlbedo(nv, alphaS);
    const float3 diff = albedo * (1.0 - metallic) * (diffScale / kPi);
    const float3 sheen = sc * (D_Charlie(nh, alphaS) * V_Ashikhmin(nv, nl));
    return (diff + sheen) * nl;
}

float3 BrdfAnisotropic(float3 n, float3 anisoT, float3 anisoB, float3 v, float3 l,
                       float3 albedo, float3 f0, float metallic, float roughness, float anisotropy)
{
    const float nl = saturate(dot(n, l));
    if (nl <= 0.0) return 0.0;
    const float3 h = normalize(v + l);
    const float nv = max(dot(n, v), 1e-4);
    const float nh = saturate(dot(n, h));
    const float vh = saturate(dot(v, h));

    const float a = roughness * roughness;
    const float aniso = clamp(anisotropy, -0.98, 0.98);
    const float at = max(a * (1.0 + aniso), 0.001);
    const float ab = max(a * (1.0 - aniso), 0.001);

    const float3 F = F_Schlick(f0, vh);
    const float3 Fdiff = max(F, F_Schlick(f0, nv));
    const float D = D_GGX_Aniso(nh, dot(anisoT, h), dot(anisoB, h), at, ab);
    const float V = V_SmithCorrelated_Aniso(at, ab, dot(anisoT, v), dot(anisoB, v), dot(anisoT, l), dot(anisoB, l), nv, nl);
    const float3 spec = (D * V) * F;
    const float3 diff = (1.0 - Fdiff) * (1.0 - metallic) * albedo / kPi;
    return (diff + spec) * nl;
}

float3 BrdfSubsurface(float3 n, float3 v, float3 l, float3 albedo, float3 f0, float metallic, float roughness,
                      float3 sssColor, float sssRadius)
{
    const float rawNl = dot(n, l);
    const float nl = saturate(rawNl);
    const float nv = max(dot(n, v), 1e-4);
    const float3 Fnv = F_Schlick(f0, nv);
    float3 spec = 0.0;
    float3 F = Fnv;
    if (nl > 0.0)
    {
        const float3 h = normalize(v + l);
        const float nh = saturate(dot(n, h));
        const float vh = saturate(dot(v, h));
        const float a = roughness * roughness;
        F = F_Schlick(f0, vh);
        spec = D_GGX(nh, a) * V_SmithCorrelated(nv, nl, a) * F * nl;
    }
    const float3 Fdiff = max(F, Fnv);
    const float scatter = saturate(sssRadius);
    const float w = 0.5 * scatter;
    const float nlDiff = nl / kPi;
    const float wrapDiff = saturate(rawNl + w) / (kPi * (1.0 + w) * (1.0 + w));
    const float3 tint = lerp(1.0.xxx, saturate(sssColor), saturate(1.0 - nl));
    const float3 diff = (1.0 - Fdiff) * (1.0 - metallic) * albedo * lerp(nlDiff.xxx, tint * wrapDiff, scatter);
    return diff + spec;
}

float3 BrdfTwoSidedFoliage(float3 n, float3 v, float3 l, float3 albedo, float3 f0, float metallic, float roughness,
                           float3 sssColor, float sssRadius)
{
    const float rawNl = dot(n, l);
    const float nl = saturate(rawNl);
    const float nv = max(dot(n, v), 1e-4);
    const float3 Fnv = F_Schlick(f0, nv);
    float3 spec = 0.0;
    float3 F = Fnv;
    if (nl > 0.0)
    {
        const float3 h = normalize(v + l);
        const float nh = saturate(dot(n, h));
        const float vh = saturate(dot(v, h));
        const float a = roughness * roughness;
        F = F_Schlick(f0, vh);
        spec = D_GGX(nh, a) * V_SmithCorrelated(nv, nl, a) * F * nl;
    }
    const float3 Fdiff = max(F, Fnv);
    const float transWeight = 0.5 * saturate(sssRadius);
    const float w = 0.25;
    const float wrapDiff = saturate(rawNl + w) / (kPi * (1.0 + w) * (1.0 + w));
    const float3 frontDiff = (1.0 - Fdiff) * (1.0 - metallic) * (1.0 - transWeight) * albedo * wrapDiff;

    const float backLambert = saturate(-rawNl) / kPi;
    const float backForward = (2.5 / kPi) * pow(saturate(dot(v, -l)), 4.0) * saturate(-rawNl + 0.15);
    const float3 trans = (1.0 - Fnv) * (1.0 - metallic) * transWeight * albedo * saturate(sssColor) *
                         lerp(backLambert, backForward, 0.35);
    return frontDiff + spec + trans;
}

uint CascadeIndex(float3 worldPos)
{
    const float d = dot(worldPos - g_View.cameraPos.xyz, g_View.cameraForward.xyz);
    uint c = 0;
    [unroll]
    for (uint i = 0; i < kMaxCascades - 1; ++i)
    {
        if (d > g_View.cascadeSplits[i] && i + 1 < g_View.cascadeCount) c = i + 1;
    }
    return c;
}

// T19.1: the texels of a small kernel nearly always lie in one page. Its address is then looked up once, and the depths are
// gathered four at a time: the same texels as one lookup per tap, for a third of the reads.
bool VsmPageOrigin(ByteAddressBuffer table, ByteAddressBuffer tags, uint level, int2 page, out uint2 origin)
{
    const uint entry = VsmEntry(level, page);
    const uint e = table.Load(entry * 4);
    origin = VsmPhysicalOrigin(e & kVsmPageMask);
    return (e & (kVsmValid | kVsmDirty)) == kVsmValid && tags.Load(entry * 4) == VsmTag(level, page);
}
int2 VsmPageOf(int2 t) { return int2(floor(float2(t) / float(kVsmPageTexels))); }
// Depths of the 2x2 texels whose lowest corner is virtual texel `t`; x and y as GatherRed gives them.
float4 VsmGather(Texture2D<float> pool, uint2 origin, int2 page, int2 t)
{
    const int2 local = t - page * int(kVsmPageTexels);
    const float2 corner = float2(origin) + float2(local.x + 1, int(kVsmPageTexels) - 1 - local.y);  // rows run downwards in the pool
    return pool.GatherRed(g_PointClamp, corner / float2(kVsmPoolWidth, kVsmPoolHeight));
}

// Virtual shadow map lookup: 3x3 PCF on the finest resident level; falls back to coarser
// levels while pages are still being allocated. `level` reports the level used (debug).
static const uint kVsmNoPage = 0xFFu;  // level: no page is there (yet)
float VsmShadow(float3 worldPos, float3 n, out uint level)
{
    const float3 lp0 = VsmLightPosNew(worldPos), ln = mul(n, (float3x3)g_View.vsmLight);
    level = 0;
    if (!VsmSelectLevel(worldPos, lp0, level)) return 1.0;

    ByteAddressBuffer table = ResourceDescriptorHeap[g_View.vsmPageTableSrv];
    ByteAddressBuffer tags  = ResourceDescriptorHeap[g_View.vsmTagSrv];
    Texture2D<float> pool   = ResourceDescriptorHeap[g_View.vsmPoolSrv];
    const float range = g_View.vsmParams.z - g_View.vsmParams.y;

    for (uint attempt = 0; attempt < 3 && level < VsmLevelCount(); ++attempt, ++level)
    {
        const float texel = VsmPageWorld(level) / float(kVsmPageTexels);
        // Normal offset of ~1.5 texels removes acne without visible peter-panning.
        const float3 lp = VsmLightPosOf(lp0 + ln * texel * 1.5, level);
        // The pages are drawn without a slope bias. A tap is up to 2 texels away on each axis, and the depth of a tilted
        // surface changes by 2 * (|x| + |y|) / z of its normal in light space on the way; the normal offset covers 1.5 / z.
        // Under a low sun the rest is more than the constant bias of one texel.
        const float3 nl = abs(ln);
        const float slopeBias = max(2.0 * (nl.x + nl.y) - 1.5, 0.0) / max(nl.z, 1.0 / 12.0);
        const float depth = VsmDepth(lp.z) + texel * max(1.0, 0.25 + slopeBias) / range;
        const float2 vt = lp.xy / texel - 0.5;
        const int2 base = int2(floor(vt));
        const int2 first = VsmPageOf(base - 1);
        [branch] if (all(first == VsmPageOf(base + 1)))
        {
            uint2 origin;
            if (!VsmPageOrigin(table, tags, level, first, origin)) continue;
            // Four overlapping quads cover the 3x3 texels. GatherRed: x = left below, y = right below, z = right above, w = left above
            // on the screen; `above` is the higher virtual row.
            const float4 a = depth >= VsmGather(pool, origin, first, base - 1);
            const float4 b = depth >= VsmGather(pool, origin, first, base + int2(0, -1));
            const float4 c = depth >= VsmGather(pool, origin, first, base + int2(-1, 0));
            const float4 d = depth >= VsmGather(pool, origin, first, base);
            return (dot(a, 1.0.xxxx) + b.y + b.z + c.z + c.w + d.z) / 9.0;
        }
        float lit = 0.0;
        bool resident = true;
        [unroll]
        for (int y = -1; y <= 1; ++y)
        {
            [unroll]
            for (int x = -1; x <= 1; ++x)
            {
                const int2 t = base + int2(x, y);
                const int2 page = int2(floor(float2(t) / float(kVsmPageTexels)));
                const uint entry = VsmEntry(level, page);
                const uint e = table.Load(entry * 4);
                if ((e & (kVsmValid | kVsmDirty)) != kVsmValid || tags.Load(entry * 4) != VsmTag(level, page))
                {
                    resident = false;
                    continue;
                }
                const int2 local = t - page * int(kVsmPageTexels);
                const uint2 phys = VsmPhysicalOrigin(e & kVsmPageMask) + uint2(local.x, kVsmPageTexels - 1 - local.y);
                lit += depth >= pool.Load(int3(phys, 0)) ? 1.0 : 0.0;
            }
        }
        if (resident) return lit / 9.0;
    }
    level = kVsmNoPage;
    return 1.0;
}

float SunShadow(float3 worldPos, float3 n, out uint cascade)
{
    if ((g_View.vsmFlags & 1) != 0) return VsmShadow(worldPos, n, cascade);
    cascade = CascadeIndex(worldPos);
    if (g_View.sunColor.w == 0.0 || g_View.shadowAtlasSrv == kInvalidIndex) return 1.0;
    const float d = dot(worldPos - g_View.cameraPos.xyz, g_View.cameraForward.xyz);
    if (d > g_View.cascadeSplits[g_View.cascadeCount - 1]) return 1.0;

    // Normal offset scaled by the cascade's texel size removes acne without peter-panning.
    const float texel = g_View.cascadeTexelWorld[cascade];
    const float3 p = worldPos + n * texel * 1.5;
    const float4 clip = mul(float4(p, 1.0), g_View.cascadeViewProj[cascade]);
    const float3 ndc = clip.xyz / clip.w;
    float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0) || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;

    const float2 quadrant = float2(cascade & 1, cascade >> 1) * 0.5;
    const float atlasTexel = 0.5 / g_View.cascadeResolution;
    Texture2D<float> atlas = ResourceDescriptorHeap[g_View.shadowAtlasSrv];
    const float ref = ndc.z + 0.0002;  // reversed-Z: larger = closer to the light

    float lit = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const float2 tap = clamp(uv * 0.5 + float2(x, y) * atlasTexel, 0.0, 0.5 - atlasTexel) + quadrant;
            lit += atlas.SampleCmpLevelZero(g_ShadowCmp, tap, ref);
        }
    }
    return lit / 9.0;
}

// Single-tap sun shadow for participating media (volumetric fog): no normal offset, no PCF.
// Froxels are jittered and temporally accumulated, which does the filtering.
float SunShadowPoint(float3 worldPos, float biasTexels = 2.0)
{
    if ((g_View.vsmFlags & 1) != 0)
    {
        const float3 lpNew = VsmLightPosNew(worldPos);
        uint level = 0;
        if (!VsmSelectLevel(worldPos, lpNew, level)) return 1.0;
        ByteAddressBuffer table = ResourceDescriptorHeap[g_View.vsmPageTableSrv];
        ByteAddressBuffer tags  = ResourceDescriptorHeap[g_View.vsmTagSrv];
        Texture2D<float> pool   = ResourceDescriptorHeap[g_View.vsmPoolSrv];
        const float range = g_View.vsmParams.z - g_View.vsmParams.y;
        for (uint attempt = 0; attempt < 3 && level < VsmLevelCount(); ++attempt, ++level)
        {
            const float texel = VsmPageWorld(level) / float(kVsmPageTexels);
            const float3 lp0 = VsmLightPosOf(lpNew, level);
            const float depth = VsmDepth(lp0.z) + texel * biasTexels / range;
            const int2 t = int2(floor(lp0.xy / texel));
            const int2 page = int2(floor(float2(t) / float(kVsmPageTexels)));
            const uint entry = VsmEntry(level, page);
            const uint e = table.Load(entry * 4);
            if ((e & (kVsmValid | kVsmDirty)) != kVsmValid || tags.Load(entry * 4) != VsmTag(level, page)) continue;
            const int2 local = t - page * int(kVsmPageTexels);
            const uint2 phys = VsmPhysicalOrigin(e & kVsmPageMask) + uint2(local.x, kVsmPageTexels - 1 - local.y);
            return depth >= pool.Load(int3(phys, 0)) ? 1.0 : 0.0;
        }
        return 1.0;
    }
    if (g_View.sunColor.w == 0.0 || g_View.shadowAtlasSrv == kInvalidIndex) return 1.0;
    const float d = dot(worldPos - g_View.cameraPos.xyz, g_View.cameraForward.xyz);
    if (d > g_View.cascadeSplits[g_View.cascadeCount - 1]) return 1.0;
    const uint cascade = CascadeIndex(worldPos);
    const float4 clip = mul(float4(worldPos, 1.0), g_View.cascadeViewProj[cascade]);
    const float3 ndc = clip.xyz / clip.w;
    const float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0) || ndc.z < 0.0 || ndc.z > 1.0) return 1.0;
    const float atlasTexel = 0.5 / g_View.cascadeResolution;
    const float2 tap = clamp(uv * 0.5, 0.0, 0.5 - atlasTexel) + float2(cascade & 1, cascade >> 1) * 0.5;
    Texture2D<float> atlas = ResourceDescriptorHeap[g_View.shadowAtlasSrv];
    return atlas.SampleCmpLevelZero(g_ShadowCmp, tap, ndc.z + 0.0004);
}

// The slot's view rebuilt from the light itself, exactly as WorldRenderer.cpp fills GpuLocalShadowView, so the
// lookup skips one dependent 48-byte load per light and pixel (cluster list -> Light -> view -> page table ->
// pool). The page passes keep reading the uploaded views; for spots the rebuilt basis can differ from them
// only by float rounding (far below a texel).
LocalShadowView VsmLocalViewOfLight(Light L)
{
    LocalShadowView v;
    v.position = L.position;
    v.range    = L.range;
    v.forward  = L.direction;
    const float3 helper = abs(L.direction.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
    v.up = normalize(helper - L.direction * dot(L.direction, helper));
    if (L.type == 2)
    {
        const float cosOuter = clamp(-L.spotOffset / L.spotScale, 0.02, 1.0);  // outer cone <= ~89 degrees
        v.tanHalfFov = sqrt(1.0 - cosOuter * cosOuter) / cosOuter;
        if (IsStrike(L)) v.tanHalfFov = L.pad.y;  // T26.1: lights to all sides, its map lies around the camera
        v.faces = 1;
    }
    else
    {
        v.tanHalfFov = 1.0;
        v.faces = 6;
    }
    return v;
}

// T9.1 local-light VSM lookup: 2x2 bilinear PCF (one hardware tap) on the finest resident mip of the light's face, falling
// back to coarser mips while pages are allocated; unshadowed (1) when nothing is resident.
float LocalShadow(Light L, float3 worldPos, float3 n)
{
    if (L.shadowSlot == kVsmNoShadowSlot || g_View.localShadowViewSrv == kInvalidIndex || (g_View.vsmFlags & 1) == 0) return 1.0;
    const LocalShadowView v = VsmLocalViewOfLight(L);
    const uint face = VsmLocalFaceOf(v, worldPos);
    const float z0 = VsmLocalViewPos(v, face, worldPos).z;
    if (z0 <= kVsmLocalNear) return 1.0;

    ByteAddressBuffer table = ResourceDescriptorHeap[g_View.vsmPageTableSrv];
    Texture2D<float> pool   = ResourceDescriptorHeap[g_View.vsmPoolSrv];
    for (uint mip = VsmLocalSelectMip(v, worldPos, z0); mip < kVsmLocalMips; ++mip)
    {
        const float texel = VsmLocalTexelWorld(v, z0, mip);
        // Normal offset of 1.5 texels plus a 1-texel receiver pull toward the light (acne).
        const float3 q = worldPos + n * texel * 1.5;
        float3 uvd;
        if (!VsmLocalProject(v, face, q, uvd) && IsStrike(L)) return 1.0;
        const float ref = kVsmLocalNear / max(VsmLocalViewPos(v, face, q).z - texel, kVsmLocalNear);
        const int res = int((kVsmLocalPages0 * kVsmPageTexels) >> mip);
        const float2 pt = clamp(uvd.xy * float(res) - 0.5, 0.0, float(res - 1) - 1e-3);
        // 2x2 bilinear PCF = 1 table load + 1 hardware compare tap. At a page seam the footprint is
        // pulled back inside the page (<= 0.5 texel shift) instead of a 4-tap path: fewer registers.
        const uint2 page = uint2(pt) / kVsmPageTexels;
        const float2 local = min(pt - float2(page * kVsmPageTexels), float(kVsmPageTexels - 1) - 1e-3);
        const uint e = table.Load(VsmLocalEntry(L.shadowSlot, face, mip, page) * 4);
        if ((e & (kVsmValid | kVsmDirty)) != kVsmValid) continue;
        const float2 phys = float2(VsmPhysicalOrigin(e & kVsmPageMask)) + local + 0.5;
        return pool.SampleCmpLevelZero(g_ShadowCmp, phys / float2(kVsmPoolWidth, kVsmPoolHeight), ref);
    }
    return 1.0;
}

// One shadow-map lookup of LocalShadowArea. q lies on the receiver's plane. Returns false when no page is resident;
// lit = compare result, w = receiver / stored distance - 1 (0 = nothing in front).
bool LocalShadowTap(LocalShadowView v, uint slot, uint firstMip, float3 q, float3 n, bool filter, out float lit, out float w)
{
    lit = 1.0;
    w = 0.0;
    const uint face = VsmLocalFaceOf(v, q);
    const float z0 = VsmLocalViewPos(v, face, q).z;
    if (z0 <= kVsmLocalNear) return false;
    ByteAddressBuffer table = ResourceDescriptorHeap[g_View.vsmPageTableSrv];
    Texture2D<float> pool   = ResourceDescriptorHeap[g_View.vsmPoolSrv];
    for (uint mip = firstMip; mip < kVsmLocalMips; ++mip)
    {
        const float texel = VsmLocalTexelWorld(v, z0, mip);
        const float3 p = q + n * texel * 1.5;
        float3 uvd;
        VsmLocalProject(v, face, p, uvd);
        const float z = max(VsmLocalViewPos(v, face, p).z - texel, kVsmLocalNear);
        const int res = int((kVsmLocalPages0 * kVsmPageTexels) >> mip);
        const float2 pt = clamp(uvd.xy * float(res) - 0.5, 0.0, float(res - 1) - 1e-3);
        const uint2 page = uint2(pt) / kVsmPageTexels;
        const float2 local = min(pt - float2(page * kVsmPageTexels), float(kVsmPageTexels - 1) - 1e-3);
        const uint e = table.Load(VsmLocalEntry(slot, face, mip, page) * 4);
        if ((e & (kVsmValid | kVsmDirty)) != kVsmValid) continue;
        const uint2 origin = VsmPhysicalOrigin(e & kVsmPageMask);
        if (filter) lit = pool.SampleCmpLevelZero(g_ShadowCmp, (float2(origin) + local + 0.5) / float2(kVsmPoolWidth, kVsmPoolHeight), kVsmLocalNear / z);
        else w = max(z * pool.Load(int3(origin + uint2(local + 0.5), 0)) / kVsmLocalNear - 1.0, 0.0);  // stored = near / distance
        return true;
    }
    return false;
}

// T9.9 soft shadow of an area light from the shadow map of its centre (after Fernando 2005, PCSS). The ray from P to the
// light point c + e crosses an occluder at distance zb where the ray from the centre to P + e * w does, w = (z - zb) / zb.
// So: find the mean w of the occluders the light can see, then average the light's points through it.
float LocalShadowArea(Light L, AreaShape a, float3 P, float3 n, float2 pixel)
{
    if (L.shadowSlot == kVsmNoShadowSlot || g_View.localShadowViewSrv == kInvalidIndex || (g_View.vsmFlags & 1) == 0) return 1.0;
    const LocalShadowView v = VsmLocalViewOfLight(L);
    const float3 toP = P - L.position;
    const float height = dot(n, toP);
    const float noise = frac(52.9829189 * frac(dot(pixel + float(g_View.frameIndex & 63u) * 5.588238, float2(0.06711056, 0.00583715))));
    const uint mip = VsmLocalSelectMip(v, P, VsmLocalViewPos(v, VsmLocalFaceOf(v, P), P).z);
    const uint kSearch = 5u, kFilter = 8u;
    float w = 0.0, blockers = 0.0, sum = 0.0, count = 0.0;
    for (uint i = 0; i < kSearch + kFilter; ++i)
    {
        const bool filter = i >= kSearch;
        if (i == kSearch)
        {
            if (blockers == 0.0) return 1.0;
            w /= blockers;
        }
        // R2 sequence (Roberts 2018) over the light, shifted per pixel and frame.
        const float2 u = frac(float2(0.7548776662, 0.5698402910) * float(filter ? i - kSearch : i) + float2(noise, frac(noise * 7.13)));
        const float r = sqrt(u.x), phi = 2.0 * kPi * u.y;
        const float2 e = L.type == kLightTypeDisk ? r * float2(cos(phi), sin(phi)) : u * 2.0 - 1.0;
        // Search from occluders touching P (first tap, always seen) to a third of the way from the light, most taps near P.
        const float g = (float(i) + noise) / float(kSearch);
        const float reach = filter ? w : 2.0 * g * g;
        float3 d = toP + (a.x * e.x + a.y * e.y) * reach;
        const float slope = dot(n, d);
        // Back onto the receiver's plane along the ray from the centre, so the plane never shadows itself.
        const float k = height * slope > 0.0 ? height / slope : 4.0;
        if (k > 3.0) continue;
        float lit, wb;
        if (!LocalShadowTap(v, L.shadowSlot, mip, L.position + d * k, n, filter, lit, wb)) continue;
        if (filter)
        {
            sum += lit;
            count += 1.0;
        }
        else if (wb > 0.0 && wb >= reach * 0.8)  // the ray to this light point really meets it
        {
            w += wb;
            blockers += 1.0;
        }
    }
    return count > 0.0 ? sum / count : 1.0;
}

// Shadow-map thickness along the sun ray (in metres) for thin-object transmission (T8.2).
// Works with both VSM (reversed linear light depth in physical pool) and CSM (ortho atlas).
// Returns 0 for zero-thickness planes/leaves directly facing the sun on their back side,
// chord thickness in metres for solid meshes, and large distance when externally shadowed.
float SunShadowThickness(float3 worldPos, float3 geoN)
{
    if ((g_View.vsmFlags & 1u) != 0u)
    {
        const float3 lpNew = VsmLightPosNew(worldPos), ln = mul(geoN, (float3x3)g_View.vsmLight);
        uint level = 0;
        if (!VsmSelectLevel(worldPos, lpNew, level)) return 0.0;
        ByteAddressBuffer table = ResourceDescriptorHeap[g_View.vsmPageTableSrv];
        ByteAddressBuffer tags  = ResourceDescriptorHeap[g_View.vsmTagSrv];
        Texture2D<float> pool   = ResourceDescriptorHeap[g_View.vsmPoolSrv];
        const float range = g_View.vsmParams.z - g_View.vsmParams.y;

        for (uint attempt = 0; attempt < 3 && level < VsmLevelCount(); ++attempt, ++level)
        {
            const float texel = VsmPageWorld(level) / float(kVsmPageTexels);
            // Offset slightly inward (-geoN) to avoid grazing back-face texel stair-stepping.
            const float3 lp = VsmLightPosOf(lpNew - ln * texel, level);
            const float zSurface = VsmDepth(lp.z);
            const float2 vt = lp.xy / texel - 0.5;
            const int2 base = int2(floor(vt));
            const int2 first = VsmPageOf(base);
            [branch] if (all(first == VsmPageOf(base + 1)))
            {
                uint2 origin;
                if (!VsmPageOrigin(table, tags, level, first, origin)) continue;
                const float4 zOcc = VsmGather(pool, origin, first, base);
                return dot(select(zOcc > 1e-6, max(zOcc - zSurface, 0.0), 0.0.xxxx), 0.25.xxxx) * range;
            }
            float thickSum = 0.0;
            uint validTaps = 0u;
            [unroll]
            for (int y = 0; y <= 1; ++y)
            {
                [unroll]
                for (int x = 0; x <= 1; ++x)
                {
                    const int2 t = base + int2(x, y);
                    const int2 page = int2(floor(float2(t) / float(kVsmPageTexels)));
                    const uint entry = VsmEntry(level, page);
                    const uint e = table.Load(entry * 4);
                    if ((e & (kVsmValid | kVsmDirty)) != kVsmValid || tags.Load(entry * 4) != VsmTag(level, page)) continue;
                    const int2 local = t - page * int(kVsmPageTexels);
                    const uint2 phys = VsmPhysicalOrigin(e & kVsmPageMask) + uint2(local.x, kVsmPageTexels - 1 - local.y);
                    const float zOcc = pool.Load(int3(phys, 0));
                    // zOcc == 0 means empty depth (no caster): zero thickness.
                    const float tapThick = (zOcc > 1e-6) ? max(zOcc - zSurface, 0.0) * range : 0.0;
                    thickSum += tapThick;
                    ++validTaps;
                }
            }
            if (validTaps > 0u) return thickSum / float(validTaps);
        }
        return 0.0;
    }

    if (g_View.sunColor.w == 0.0 || g_View.shadowAtlasSrv == kInvalidIndex) return 0.0;
    const float d = dot(worldPos - g_View.cameraPos.xyz, g_View.cameraForward.xyz);
    if (d > g_View.cascadeSplits[g_View.cascadeCount - 1]) return 0.0;
    const uint cascade = CascadeIndex(worldPos);
    const float texel = g_View.cascadeTexelWorld[cascade];
    const float3 p = worldPos - geoN * texel * 1.0;
    const float4x4 m = g_View.cascadeViewProj[cascade];
    const float4 clip = mul(float4(p, 1.0), m);
    const float3 ndc = clip.xyz / clip.w;
    const float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0) || ndc.z < 0.0 || ndc.z > 1.0) return 0.0;

    // Extract orthographic cascade depth range from column 2 of cascadeViewProj.
    const float depthRange = rcp(max(length(float3(m._13, m._23, m._33)), 1e-6));
    const float2 quadrant = float2(cascade & 1, cascade >> 1) * 0.5;
    const float atlasTexel = 0.5 / g_View.cascadeResolution;
    Texture2D<float> atlas = ResourceDescriptorHeap[g_View.shadowAtlasSrv];
    float thickSum = 0.0;
    [unroll]
    for (int y = 0; y <= 1; ++y)
    {
        [unroll]
        for (int x = 0; x <= 1; ++x)
        {
            const float2 tap = clamp(uv * 0.5 + float2(float(x) - 0.5, float(y) - 0.5) * atlasTexel, 0.0, 0.5 - atlasTexel) + quadrant;
            const float zOcc = atlas.SampleLevel(g_PointClamp, tap, 0);
            thickSum += (zOcc > 1e-6) ? max(zOcc - ndc.z, 0.0) * depthRange : 0.0;
        }
    }
    return thickSum * 0.25;
}

float3 BrdfSpecularOnly(float3 n, float3 v, float3 l, float3 f0, float roughness)
{
    const float nl = saturate(dot(n, l));
    if (nl <= 0.0) return 0.0;
    const float3 h = normalize(v + l);
    const float nv = max(dot(n, v), 1e-4);
    const float nh = saturate(dot(n, h));
    const float vh = saturate(dot(v, h));
    const float a = roughness * roughness;
    return D_GGX(nh, a) * V_SmithCorrelated(nv, nl, a) * F_Schlick(f0, vh) * nl;
}

// T13.2: cosine of a light, through the cornea where there is one (defined below).
float DiffuseShare(float3 n, float3 l);

// T13.1: two highlights of different roughness, the second one with the share `mix`.
float3 SkinSpecular(float3 n, float3 v, float3 l, float3 f0, float roughness, float roughness2, float mix)
{
    const float3 first = BrdfSpecularOnly(n, v, l, f0, roughness);
    return mix > 0.0 ? lerp(first, BrdfSpecularOnly(n, v, l, f0, roughness2), mix) : first;
}
float3 SkinSpecularChange(float3 n, float3 v, float3 l, float3 f0, float roughness, float roughness2, float mix)
{
    return mix > 0.0 ? (BrdfSpecularOnly(n, v, l, f0, roughness2) - BrdfSpecularOnly(n, v, l, f0, roughness)) * mix : 0.0;
}

// Burley two-exponential transmission transmittance through thickness s (metres).
float3 BurleyTransmission(float thicknessMeters, float3 sssColor, float sssRadius)
{
    const float3 d = max(saturate(sssColor) * (saturate(sssRadius) * 0.06), 1e-4);
    const float s = max(thicknessMeters, 0.0);
    return 0.25 * exp(-s / d) + 0.75 * exp(-s / (3.0 * d));
}

// Thin-object backlit transmission irradiance (ears, leaves) before post-scatter albedo.
float3 EvaluateThinTransmission(float3 n, float3 geoN, float3 v, float3 l, float metallic,
                                float3 sssColor, float sssRadius, float thicknessMeters)
{
    const float backSide = saturate(dot(-geoN, l) + 0.25);
    if (backSide <= 0.0) return 0.0;
    const float backNl = saturate(dot(-n, l) + 0.20) / 1.20;
    const float backView = pow(saturate(dot(v, -l)), 3.0);
    const float3 T = BurleyTransmission(thicknessMeters, sssColor, sssRadius);
    return (1.0 - metallic) * saturate(sssRadius) * saturate(sssColor) * T *
           (0.45 * backNl + 1.15 * backView * backSide) / kPi;
}

// T9.3: specular occlusion as the fraction of the reflection cone inside the visibility cone
// (Jimenez et al. 2016, "Practical Real-Time Strategies for Accurate Indirect Occlusion"). The
// cap intersection uses the smoothstep fit of Oat & Sander 2007; visibility cone from the
// cosine-weighted AO (cos a = sqrt(1 - ao)) around the bent normal, specular cone fitted to
// the GGX lobe (cos a = 0.1^(alpha^2)).
float ConeSpecularOcclusion(float3 bentN, float3 r, float ao, float roughness)
{
    const float cosV = sqrt(saturate(1.0 - ao));
    const float alpha = roughness * roughness;
    const float cosS = min(exp2(-3.32193 * alpha * alpha), 0.9999);
    const float rv = acos(cosV), rs = acos(cosS), d = acos(clamp(dot(bentN, r), -1.0, 1.0));
    float frac;
    if (min(rv, rs) <= max(rv, rs) - d) frac = 1.0;          // one cap inside the other
    else if (rv + rs <= d) frac = 0.0;                        // disjoint
    else
    {
        const float delta = abs(rv - rs);
        frac = smoothstep(0.0, 1.0, 1.0 - saturate((d - delta) / max(rv + rs - delta, 1e-4)));
    }
    return saturate(frac * (1.0 - max(cosV, cosS)) / (1.0 - cosS));
}

float3 HashColor(uint id)
{
    uint h = id * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return float3(h & 0xFF, (h >> 8) & 0xFF, (h >> 16) & 0xFF) / 255.0;
}

// Shader permutation: SHADE_TEXTURES=0 compiles out every material-texture path (used by
// the material-binned resolve for materials without textures).
// T19.1: code a view has no use for still costs registers in every pixel, so the visibility-buffer passes run a variant without it
// (WorldRenderer::leanShading). Bits: 1 debug views, 2 weather layers and parallax, 4 wet surfaces, 8 every model but Standard
// and foliage, fur strands with them (only with SHADE_MODEL < 0), 16 skin under fur. A variant shades exactly like the full shader.
#ifndef SHADE_FEATURES
#define SHADE_FEATURES 31
#endif
#define SHADE_DEBUG   ((SHADE_FEATURES & 1) != 0)
#define SHADE_LAYERS  ((SHADE_FEATURES & 2) != 0)
#define SHADE_WETNESS ((SHADE_FEATURES & 4) != 0)
#define SHADE_RARE    ((SHADE_FEATURES & 8) != 0)
#define SHADE_UNDERFUR ((SHADE_FEATURES & 16) != 0)

#ifndef SHADE_TEXTURES
#define SHADE_TEXTURES 1
#endif

// Shader permutation: SHADE_MODEL=-1 dispatches dynamically on m.flags>>8 (non-binned
// resolve and forward path); 0..5 compiles a dedicated single-model shader for binning.
#ifndef SHADE_MODEL
#define SHADE_MODEL -1
#endif

// Shader permutation: AREA_LIGHTS=0 leaves out rectangle / disk lights (T9.9; scenes without any).
#ifndef AREA_LIGHTS
#define AREA_LIGHTS 1
#endif

// T13.2: eyes are shaded by the Subsurface permutation (the white of the eye scatters light as well).
#define EYE_CODE (SHADE_MODEL == 4 || (SHADE_MODEL < 0 && SHADE_RARE))
#if EYE_CODE
#include "Eye.hlsli"
#endif
#if SHADE_MODEL == 6 || (SHADE_MODEL < 0 && SHADE_RARE)
#include "Hair.hlsli"
#endif

float3 EvaluateDirectBrdf(uint model, Material m, float3 n, float3 anisoT, float3 anisoB, float3 v, float3 l,
                          float3 albedo, float3 f0, float metallic, float roughness)
{
#if SHADE_MODEL == 0
    return Brdf(n, v, l, albedo, f0, metallic, roughness);
#elif SHADE_MODEL == 1
    return BrdfClearCoat(n, v, l, albedo, f0, metallic, roughness, m.clearCoat, m.clearCoatRoughness);
#elif SHADE_MODEL == 2
    return BrdfCloth(n, v, l, albedo, metallic, m.sheenColor, m.sheenRoughness);
#elif SHADE_MODEL == 3
    return BrdfAnisotropic(n, anisoT, anisoB, v, l, albedo, f0, metallic, roughness, m.anisotropy);
#elif SHADE_MODEL == 4
    return BrdfSubsurface(n, v, l, albedo, f0, metallic, roughness, m.subsurfaceColor, m.subsurfaceRadius);
#elif SHADE_MODEL == 5
    return BrdfTwoSidedFoliage(n, v, l, albedo, f0, metallic, roughness, m.subsurfaceColor, m.subsurfaceRadius);
#elif SHADE_MODEL == 6
    return HairLight(anisoT, n, v, l, albedo, roughness, 0.5);   // hair cards: a layer or so above
#else
#if SHADE_RARE
    if (model == kShadingHair) return HairLight(anisoT, n, v, l, albedo, roughness, 0.5);
#endif
    if (model == kShadingStandard) return Brdf(n, v, l, albedo, f0, metallic, roughness);
    if (model == kShadingClearCoat) return BrdfClearCoat(n, v, l, albedo, f0, metallic, roughness, m.clearCoat, m.clearCoatRoughness);
    if (model == kShadingCloth) return BrdfCloth(n, v, l, albedo, metallic, m.sheenColor, m.sheenRoughness);
    if (model == kShadingAnisotropic) return BrdfAnisotropic(n, anisoT, anisoB, v, l, albedo, f0, metallic, roughness, m.anisotropy);
    if (model == kShadingSubsurface) return BrdfSubsurface(n, v, l, albedo, f0, metallic, roughness, m.subsurfaceColor, m.subsurfaceRadius);
    if (model == kShadingTwoSidedFoliage) return BrdfTwoSidedFoliage(n, v, l, albedo, f0, metallic, roughness, m.subsurfaceColor, m.subsurfaceRadius);
    return Brdf(n, v, l, albedo, f0, metallic, roughness);
#endif
}

// ---- texture streaming -----------------------------------------------------------------
// Set by the caller (material resolve / forward PS) on the pixels that report feedback.
static bool g_StreamFeedback = false;

static float2 g_StreamCorner = 0.0;  // which corner of its footprint this pixel reports for tiled textures

// Writes the mip this lookup wants to the feedback buffer (an atomic only when it raises the stored value).
void StreamRequest(Texture2D<float4> t, uint slot, float2 uv, float2 dx, float2 dy)
{
    if (!g_StreamFeedback || slot == kInvalidIndex || g_View.streamFeedbackUav == kInvalidIndex) return;
    uint address = slot * 4, mip;
    const float residency = StreamResidency(slot);
    if (residency > -1.5) mip = (uint)clamp(floor(StreamLod(t, dx, dy)), 0.0, 15.0);
    else
    {
        // Pixels take turns naming the four corners, so tiles that only the filter reaches load too.
        const StreamTiles tiles = LoadStreamTiles(residency);
        const float lod = StreamTileLod(tiles, dx, dy);
        if (lod >= (float)tiles.tail) return;
        mip = (uint)max(lod, 0.0);
        const uint2 cell = StreamCell(tiles, uv + g_StreamCorner * StreamReach(tiles, dx, dy, lod, max(lod, 0.0)));
        address = (tiles.feedback + cell.y * tiles.cells.x + cell.x) * 4;
    }
    const uint value = 16u - mip;
    RWByteAddressBuffer feedback = ResourceDescriptorHeap[g_View.streamFeedbackUav];
    // Plain load first: once the entry holds this value, later pixels skip the atomic
    // (no wave intrinsics under divergent control flow).
    if (feedback.Load(address) < value) feedback.InterlockedMax(address, value);
}

float4 SampleMaterialTexture(uint srv, uint slot, float2 uv, float2 dx, float2 dy, float4 notResident)
{
    Texture2D<float4> t = ResourceDescriptorHeap[NonUniformResourceIndex(srv)];
    StreamRequest(t, slot, uv, dx, dy);
    const float lodClamp = StreamLodClamp(t, slot, uv, dx, dy);
    if (lodClamp < 0.0) return notResident;
    return t.SampleGrad(g_AnisoWrap, uv, dx, dy, int2(0, 0), lodClamp);
}

// T25.7: pixel art. Square pixels with a rim of one screen pixel; seen from afar the usual filter.
float2 SharpPixels(uint srv, float2 uv, float2 dx, float2 dy)
{
    Texture2D<float4> t = ResourceDescriptorHeap[NonUniformResourceIndex(srv)];
    float2 size;
    t.GetDimensions(size.x, size.y);
    const float2 p = uv * size, wide = clamp((abs(dx) + abs(dy)) * size, 1e-4, 1.0), seam = floor(p + 0.5);
    return (seam + clamp((p - seam) / wide, -0.5, 0.5)) / size;
}

float3 MipColor(float mip)
{
    const float3 c[8] = { float3(1, 0.15, 0.15), float3(1, 0.55, 0.1), float3(1, 1, 0.15), float3(0.2, 1, 0.2),
                          float3(0.15, 1, 1), float3(0.2, 0.4, 1), float3(0.8, 0.3, 1), float3(0.6, 0.6, 0.6) };
    return c[(uint)clamp(mip, 0.0, 7.0)];
}

// T16.3: procedural radial fracture cracks & charred scorch crater (DecalPattern::RadialCracks).
float DecalHash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}
float DecalNoise2(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = DecalHash21(i);
    float b = DecalHash21(i + float2(1.0, 0.0));
    float c = DecalHash21(i + float2(0.0, 1.0));
    float d = DecalHash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}
float DecalFbm(float2 p)
{
    float v = 0.0, amp = 0.5;
    [unroll] for (int k = 0; k < 3; ++k) { v += amp * DecalNoise2(p); p = p * 2.07 + float2(13.1, 7.7); amp *= 0.5; }
    return v;
}
// Returns (crackMask [0..1], scorchMask [0..1], craterHeight [-1..0]) in local q in [-1, 1]^2.
float3 EvalScorchCracks(float2 q, float edge)
{
    const float r = length(q);
    // Multi-scale rocky domain warp for crisp jagged stone fissures
    const float2 warp1 = float2(DecalFbm(q * 3.6 + float2(1.7, 9.2)) - 0.5,
                                DecalFbm(q * 3.6 + float2(8.3, 2.8)) - 0.5);
    const float2 warp2 = float2(DecalNoise2(q * 11.5 + float2(3.1, 6.4)) - 0.5,
                                DecalNoise2(q * 11.5 + float2(5.7, 1.9)) - 0.5);
    const float2 qw = q + warp1 * (0.20 + 0.14 * r) + warp2 * 0.045;
    const float rw = length(qw);
    const float ang = atan2(qw.y, qw.x);

    // 7 primary jagged radial fissures + 14 finer branching cracks + 2 shattered stress rings
    const float spokes = 7.0;
    const float sector = ang * (spokes / 6.2831853);
    const float spokeDist = abs(frac(sector + 0.5) - 0.5) * (6.2831853 / spokes) * max(rw, 0.06);
    const float secSector = ang * (14.0 / 6.2831853) + 0.42;
    const float secDist = abs(frac(secSector + 0.5) - 0.5) * (6.2831853 / 14.0) * max(rw, 0.10);
    const float ringDist = min(abs(rw - 0.25), abs(rw - 0.50));

    // Sharp tapering fissure widths: wide molten pit at center, razor-thin jagged tips outward
    const float coreMask = saturate(1.0 - rw * 1.15);
    const float wPrimary = lerp(0.0055, 0.036, coreMask * coreMask);
    const float wSec     = lerp(0.0035, 0.017, coreMask);
    const float cPrimary = 1.0 - smoothstep(wPrimary * 0.25, wPrimary, spokeDist);
    const float cSec     = (1.0 - smoothstep(wSec * 0.25, wSec, secDist)) * smoothstep(0.14, 0.34, rw) * 0.80;
    const float cRing    = (1.0 - smoothstep(0.005, 0.020, ringDist)) * (0.45 + 0.55 * DecalNoise2(qw * 8.5)) * 0.72;
    const float cCenter  = 1.0 - smoothstep(0.04, 0.16, rw);
    const float crack    = saturate(max(max(cPrimary, cSec), max(cRing, cCenter)) * (1.0 - smoothstep(0.58, 0.90, r)));

    const float sootNoise = DecalFbm(q * 3.4 + float2(4.1, 5.9));
    const float rSoot     = r + (sootNoise - 0.5) * 0.34;
    const float scorch    = saturate((0.92 - rSoot) / max(edge, 0.08)) * (0.72 + 0.28 * sootNoise);
    const float height    = -0.28 * saturate(1.0 - r * r) - 0.72 * crack;
    return float3(crack, scorch, height);
}

// T8.4 deferred decals: box projectors clustered in the light grid (cells after the light
// cells), applied before lighting. Normals blend with Reoriented Normal Mapping
// (Barre-Brisebois & Hill, "Blending in Detail", 2012) in the decal's frame.
void ApplyDecalList(uint2 cell, float4 p, bool dynamicSurface, bool terrain, float3 geoN, inout float3 albedo, inout float roughness, inout float3 n, inout float3 emissive)
{
    StructuredBuffer<uint> list    = ResourceDescriptorHeap[g_View.clusterIndexSrv];
    StructuredBuffer<Decal> decals = ResourceDescriptorHeap[g_View.decalSrv];
    for (uint i = 0; i < cell.y; ++i)
    {
        // most listed decals miss the pixel: reject on the 16 B sphere, then the 48 B box rows
        const uint di = list[cell.x + i];
        const float4 sph = decals[di].sphere;
        const float3 ds = p.xyz - sph.xyz;
        if (dot(ds, ds) > sph.w * sph.w) continue;
        const float4 r0 = decals[di].toLocal[0], r1 = decals[di].toLocal[1], r2 = decals[di].toLocal[2];
        const float3 lp = float3(dot(r0, p), dot(r1, p), dot(r2, p));
        const float2 q = lp.xz * 2.0;  // procedural round splat in local xz
        const float r2q = dot(q, q);
        if (abs(lp.y) >= 0.5 || r2q >= 1.0) continue;
        const Decal d = decals[di];
        const uint flags = asuint(d.params.w);
        if (dynamicSurface && (flags & 2u) == 0u) continue;
        if (terrain && (flags & 4u) != 0u) continue;  // T11.2: part of the ground's virtual texture
        // angle fade on the geometric normal: surfaces nearly parallel to the projection axis
        // fade out instead of showing the stretched projection
        const float angleFade = saturate((dot(geoN, r1.xyz) * rsqrt(dot(r1.xyz, r1.xyz)) - d.params.y) / max(1.0 - d.params.y, 1e-3) * 4.0);
        // soft at the rim and at the box's top/bottom faces
        const float r = sqrt(r2q);
        const float edge = max(d.params.z, 1e-3);
        const float vertFade = saturate((0.5 - abs(lp.y)) / (edge * 0.5)) * angleFade * d.color.a;
        if (vertFade <= 0.0) continue;
        const float3 axisX = normalize(r0.xyz), axisY = normalize(r1.xyz), axisZ = normalize(r2.xyz);
        if ((flags & 8u) != 0u)
        {
            const float3 sc = EvalScorchCracks(q, edge);
            const float crack  = sc.x;
            const float scorch = sc.y;
            const float a = saturate(max(scorch, crack)) * vertFade;
            if (a <= 0.0) continue;
            if ((flags & 1u) != 0u) albedo *= lerp(1.0.xxx, d.color.rgb, scorch * vertFade);
            else                    albedo = lerp(albedo, d.color.rgb, scorch * vertFade);
            roughness = lerp(roughness, d.emissive.w, scorch * vertFade);
            const float crackHeat = crack * lerp(0.28, 1.65, saturate(1.0 - r * 1.12));
            const float coreHot   = pow(crack, 3.0) * saturate(1.0 - r * 1.25);
            emissive += (d.emissive.rgb * crackHeat + d.emissive.rgb * float3(1.15, 0.95, 0.65) * coreHot * 0.85) * vertFade;
            if (d.params.x > 0.0)
            {
                // Analytical crater + fractured crack-wall bevel normal (compute-safe, zero extra fBm evaluations)
                const float2 radDir  = q / max(r, 1e-3);
                const float2 tangDir = float2(-radDir.y, radDir.x);
                const float  lip     = (0.65 - 1.30 * crack) * saturate(1.0 - r);
                const float2 grad    = (radDir * lip + tangDir * (crack * (1.0 - crack) * 1.4)) * d.params.x;
                float3 u = normalize(float3(grad, 1.0));
                float3 t = float3(dot(n, axisX), dot(n, axisZ), dot(n, axisY));
                if (t.z > -0.99)
                {
                    t.z += 1.0;
                    u.xy = -u.xy;
                    const float3 rn = t * dot(t, u) / t.z - u;
                    n = normalize(lerp(n, normalize(rn.x * axisX + rn.y * axisZ + rn.z * axisY), a));
                }
            }
            continue;
        }
        const float a = saturate((1.0 - r) / edge) * vertFade;
        if (a <= 0.0) continue;
        if ((flags & 1u) != 0u) albedo *= lerp(1.0.xxx, d.color.rgb, a);
        else                    albedo = lerp(albedo, d.color.rgb, a);
        roughness = lerp(roughness, d.emissive.w, a);
        emissive += d.emissive.rgb * a;  // emissive mask = the decal shape
        if (d.params.x > 0.0)
        {
            // raised splat h = 1 - r^2 -> tangent-space normal (2q * strength, 1); frame (axisX, axisZ, axisY)
            float3 u = normalize(float3(q * (2.0 * d.params.x), 1.0));
            float3 t = float3(dot(n, axisX), dot(n, axisZ), dot(n, axisY));
            if (t.z > -0.99)
            {
                t.z += 1.0;
                u.xy = -u.xy;
                const float3 rn = t * dot(t, u) / t.z - u;
                n = normalize(lerp(n, normalize(rn.x * axisX + rn.y * axisZ + rn.z * axisY), a));
            }
        }
    }
}

void ApplyDecals(SurfaceInput s, float3 geoN, inout float3 albedo, inout float roughness, inout float3 n, inout float3 emissive)
{
    if (g_View.decalCount == 0u || g_View.clusterGridSrv == kInvalidIndex || (s.instFlags & 256u) != 0u) return;
    const bool dynamicSurface = (s.instFlags & 512u) != 0u;
    const float viewZ = mul(float4(s.worldPos, 1.0), g_View.view).z;
    StructuredBuffer<uint2> grid = ResourceDescriptorHeap[g_View.clusterGridSrv];
    const uint clusterCount = g_View.clusterDimX * g_View.clusterDimY * g_View.clusterDimZ;
    const uint ci = clusterCount + ClusterIndex(s.pixel, viewZ);
    // tried: a WaveActiveAllEqual(ci) scalarised copy of the loop -> resolve 0.78-0.82 ms vs 0.74 (worse)
    ApplyDecalList(grid[ci], float4(s.worldPos, 1.0), dynamicSurface, s.terrain, geoN, albedo, roughness, n, emissive);
}

// T8.5 parallax occlusion mapping: linear ray march through the height field in tangent space
// with a secant refinement between the last two layers (Tatarchuk, "Practical Parallax Occlusion
// Mapping", GDC 2006). The vis-buffer resolve has analytic UV derivatives, so every tap is a
// SampleGrad at the pixel's footprint (no divergent-derivative artefacts in the loop).
static const float kPomFullDistance = 10.0;  // metres: full depth up to here
static const float kPomCutoff       = 14.0;  // metres: no POM (and no taps) past here

float2 ParallaxOcclusionUv(Material m, float2 uv, float2 dx, float2 dy, float3 vTS, float fade)
{
    Texture2D<float4> t = ResourceDescriptorHeap[NonUniformResourceIndex(m.heightTex)];
    StreamRequest(t, m.heightSlot, uv, dx, dy);
    float lodClamp = StreamLodClamp(t, m.heightSlot, uv, dx, dy);
    const bool tiled = StreamResidency(m.heightSlot) < -1.5;  // the march can leave the tile
    if (lodClamp < 0.0) return uv;
    // more layers at grazing angles; fewer as the fade shrinks the relief
    const float steps = floor(lerp(32.0, 8.0, saturate(vTS.z)) * lerp(0.5, 1.0, fade));
    const float layer = 1.0 / steps;
    const float2 delta = -vTS.xy / max(vTS.z, 0.15) * (m.heightScale * fade * layer);
    float2 cur = uv;
    float depth = 0.0;
    float d = 1.0 - t.SampleGrad(g_AnisoWrap, cur, dx, dy, int2(0, 0), lodClamp).r;
    float prevD = d;
    [loop] for (float i = 0.0; i < steps && depth < d; i += 1.0)
    {
        cur += delta;
        depth += layer;
        prevD = d;
        if (tiled) lodClamp = StreamLodClamp(t, m.heightSlot, cur, dx, dy);
        d = 1.0 - t.SampleGrad(g_AnisoWrap, cur, dx, dy, int2(0, 0), lodClamp).r;
    }
    // secant step between the layer above (prevD vs depth - layer) and the hit (d vs depth)
    const float after = d - depth, before = prevD - (depth - layer);
    const float w = (depth > 0.0) ? saturate(after / min(after - before, -1e-5)) : 0.0;
    return cur - delta * w;
}

// T8.5 height-based layer blend (Mittring-style "height lerp"): layers whose height + weight is
// within `depth` of the tallest survive, so rock pokes through grass at its peaks instead of a
// linear cross-fade. Weights are re-normalised; absent layers (w == 0) never appear.
float4 HeightBlend(float4 w, float4 h, float depth)
{
    const float4 hw = w + h;
    const float top = max(max(hw.x, hw.y), max(hw.z, hw.w));
    const float4 r = max(hw - (top - depth), 0.0) * saturate(w * 16.0);
    return r / max(dot(r, 1.0.xxxx), 1e-4);
}

// T9.9: one rectangle / disk light. GGX and diffuse are exact shapes (AreaLights.hlsli); lobes without a fit (sheen,
// wrapped diffuse, transmission) take the light as one direction of the same solid angle.
void AddAreaLight(Light L, SurfaceInput s, Material m, uint shadingModel, float3 n, float3 geoN, float3 anisoT, float3 anisoB, float3 v,
                  float3 albedo, float3 f0, float metallic, float roughness, float skinRough, float skinMix, bool useSssPass, bool eye, float texThickness, inout float3 color, inout float3 sssDiffIrr)
{
    const float3 toC = L.position - s.worldPos;
    const float side = -dot(toC, L.direction);
    const float window = LightWindow(dot(toC, toC), L.range);
    if (window <= 0.0 || abs(side) < 1e-4 || (side < 0.0 && L.spotScale > 0.0)) return;
    const AreaShape a = AreaShapeOf(L);
    const float3 F = AreaFormFactor(L, a, s.worldPos);
    const float len = length(F);
    if (len < 1e-8) return;
    float diffuse = AreaDiffuse(F, n);
#if EYE_CODE
    if (s_Eye.iris > 0.0) diffuse = lerp(diffuse, AreaDiffuse(F, s_Eye.irisN) * EyeCaustic(F / len), s_Eye.iris);
#endif
    const bool wrapped = shadingModel == kShadingSubsurface || shadingModel == kShadingTwoSidedFoliage;
    if (diffuse <= 0.0 && !wrapped) return;  // the whole light is below the horizon
    const float vis = LocalShadowArea(L, a, s.worldPos + s.toRest, geoN, s.pixel);
    if (vis <= 0.0) return;
    const float3 E = L.color * (a.radiance * window * vis);
    const float3 l = F / len;
    if (shadingModel == kShadingCloth)
    {
        color += EvaluateDirectBrdf(shadingModel, m, n, anisoT, anisoB, v, l, albedo, f0, metallic, roughness) * E * (kPi * len);
        return;
    }
    float3 spec = AreaSpecular(L, a, s.worldPos, n, v, f0, roughness) * LightSpecular(L, roughness);
    if (skinMix > 0.0) spec = lerp(spec, AreaSpecular(L, a, s.worldPos, n, v, f0, skinRough) * LightSpecular(L, skinRough), skinMix);
    if (useSssPass || eye)
    {
        color += spec * E;
        sssDiffIrr += (1.0 - metallic) * diffuse * E;
        if (!eye) sssDiffIrr += EvaluateThinTransmission(n, geoN, v, l, metallic, m.subsurfaceColor, m.subsurfaceRadius, texThickness >= 0.0 ? texThickness : 0.05) * E * (kPi * len);
        return;
    }
    if (wrapped)
    {
        // The diffuse part of these lobes does not depend on roughness: take it without the highlight.
        const float3 lobes = EvaluateDirectBrdf(shadingModel, m, n, anisoT, anisoB, v, l, albedo, f0, metallic, 1.0) - BrdfSpecularOnly(n, v, l, f0, 1.0);
        color += (max(lobes, 0.0) * (kPi * len) + spec) * E;
        return;
    }
    const float vh = saturate(dot(v, normalize(v + l)));
    spec += (1.0 - F_Schlick(f0, vh)) * (1.0 - metallic) * albedo * diffuse;
    if (shadingModel == kShadingClearCoat)
    {
        const float c = saturate(m.clearCoat), rc = clamp(m.clearCoatRoughness, 0.03, 1.0);
        spec *= 1.0 - max(F_Schlick(0.04.xxx, vh).x, F_Schlick(0.04.xxx, max(dot(n, v), 1e-4)).x) * c;
        spec += AreaSpecular(L, a, s.worldPos, n, v, 0.04.xxx, rc) * (c * LightSpecular(L, rc));
    }
    color += spec * E;
}

float DiffuseShare(float3 n, float3 l)
{
#if EYE_CODE
    return EyeDiffuse(n, l);
#else
    return saturate(dot(n, l));
#endif
}

// T9.2 local-light contact shadow: 8-step view-space march from the surface toward the light
// position through the full-res visibility depth (same test as ContactShadowCS in Gtao.hlsl).
// Returns 1 = lit. Only called for the 4 brightest lights of the pixel's cluster cell.
float LocalContactShadow(float3 worldPos, float3 lightPos, uint2 pixel)
{
    Texture2D<float> depth = ResourceDescriptorHeap[g_View.contactDepthSrv];
    const float3 P  = mul(float4(worldPos, 1.0), g_View.view).xyz;
    const float3 LP = mul(float4(lightPos, 1.0), g_View.view).xyz;
    const float lightDist = length(LP - P);
    const float3 L = (LP - P) / max(lightDist, 1e-4);
    const float rayLen = min(clamp(P.z * 0.02, 0.2, 1.0), lightDist * 0.9);  // never march past the light
    const float stepLen = rayLen / 8.0;
    const float noise = frac(52.9829189 * frac(dot(float2(pixel) + float(g_View.frameIndex & 31u) * 5.588238, float2(0.06711056, 0.00583715))));
    const float bias = 0.0015 * P.z + 0.01;
    const float thickness = 0.05 + 0.01 * P.z;
    [loop] for (uint i = 0; i < 8u; ++i)
    {
        const float3 Q = P + L * (stepLen * (float(i) + noise + 0.5));
        if (Q.z <= g_View.cameraForward.w) break;
        const float2 ndc = Q.xy * g_View.jitter.zw / Q.z + g_View.jitter.xy;
        const float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        if (any(uv <= 0.0) || any(uv >= 1.0)) break;
        const float sz = g_View.cameraForward.w / max(depth.Load(int3(uv * g_View.viewport, 0)), 1e-7);  // reversed-Z linear depth
        const float delta = Q.z - sz;
        if (delta > bias && delta < thickness)
            return 1.0 - (1.0 - float(i) / 8.0) * saturate(2.0 - P.z / 60.0);  // soft tail + distance fade, as the sun pass
    }
    return 1.0;
}

// T8.7 layered materials. 3D value noise (hash lattice, quintic fade) evaluated in world space so
// it never repeats with the base texture's UV tiling.
float LayerHash(float3 p)
{
    p = frac(p * 0.3183099 + 0.1);
    p *= 17.0;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}
// T10.1: the lattice wraps every `period` cells (= 4096 m at the caller's frequency), so a position relative to the
// render origin plus g_View.worldTile gives the same pattern as the absolute position, without its precision loss.
float LayerNoise(float3 x, float period)
{
    float3 i = floor(x);
    const float3 f = x - i;
    i -= period * floor(i / period + 0.5);  // centred: the identity within half a period of 0 (same pattern as before)
    const float3 j = select(i + 1.0 >= period * 0.5, i + 1.0 - period, i + 1.0);
    const float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return lerp(lerp(lerp(LayerHash(i), LayerHash(float3(j.x, i.y, i.z)), u.x),
                     lerp(LayerHash(float3(i.x, j.y, i.z)), LayerHash(float3(j.x, j.y, i.z)), u.x), u.y),
                lerp(lerp(LayerHash(float3(i.x, i.y, j.z)), LayerHash(float3(j.x, i.y, j.z)), u.x),
                     lerp(LayerHash(float3(i.x, j.y, j.z)), LayerHash(float3(j.x, j.y, j.z)), u.x), u.y), u.z);
}
// world-space pattern frequencies (cycles per metre), each a whole number of cells per 4096 m
static const float kWorldTile = 4096.0;
static const float kDetailFreq = 6.0, kDetailFreq2 = 94126.0 / 24576.0;  // second octave ~3.83x
static const float kBreakupFreq = 6963.0 / 4096.0, kBreakupFreq2 = 29901.0 / 4096.0;  // ~1.7, ~7.3
static const float kDetailFullDistance = 8.0;   // metres: full detail layer up to here
static const float kDetailCutoff       = 24.0;  // metres: no detail taps past here

// Base + moss / dust / snow (masks from the world normal's up component and noise breakup) and a
// high-frequency world-space detail albedo/normal with a distance fade. Height-lerp style mask
// sharpening as in HeightBlend; snow also flattens the normal map (it fills the relief).
void ApplySurfaceLayers(Material m, SurfaceInput s, float3 geoN, inout float3 albedo, inout float metallic,
                        inout float roughness, inout float3 n)
{
    float4 L = g_View.surfaceLayers * m.layerWeight;
    const float dist = length(g_View.cameraPos.xyz - s.worldPos);
    const float detailFade = saturate((kDetailCutoff - dist) / (kDetailCutoff - kDetailFullDistance)) * L.w;
    if (detailFade > 0.0)
    {
        // two octaves at 6 and 23 cycles/m; gradient by forward differences -> normal perturbation
        const float3 p = (s.worldPos + g_View.worldTile.xyz) * kDetailFreq;
        const float e = 0.25;
        const float N1 = kWorldTile * kDetailFreq, N2 = 94126.0;
        const float h0 = LayerNoise(p, N1) + 0.5 * LayerNoise(p * kDetailFreq2, N2);
        const float hx = LayerNoise(p + float3(e, 0, 0), N1) + 0.5 * LayerNoise((p + float3(e, 0, 0)) * kDetailFreq2, N2);
        const float hy = LayerNoise(p + float3(0, e, 0), N1) + 0.5 * LayerNoise((p + float3(0, e, 0)) * kDetailFreq2, N2);
        const float hz = LayerNoise(p + float3(0, 0, e), N1) + 0.5 * LayerNoise((p + float3(0, 0, e)) * kDetailFreq2, N2);
        float3 grad = float3(hx - h0, hy - h0, hz - h0) / e;
        grad -= n * dot(grad, n);   // tangential part only
        // T9.8: traced reflections follow this normal: a polished surface has no grain to ripple them.
        const float grain = g_View.reflSurfaceUav != kInvalidIndex ? smoothstep(0.05, 0.35, roughness) : 1.0;
        n = normalize(n - grad * (0.06 * detailFade * grain));
        albedo *= lerp(1.0, 0.82 + 0.24 * h0, detailFade);
        roughness = saturate(roughness * lerp(1.0, 0.9 + 0.2 * h0, detailFade));
    }
    if (g_View.coverTint.w > 0.0 && max(L.x, L.y) > 0.0) L.xy *= OpenToSky(g_View.roofs.x, s.worldPos) * ((s.instFlags & 512u) != 0u ? 0.4 : 1.0);  // T26.1: what falls from the sky; little stays on who moves
    if (max(L.x, max(L.y, L.z)) <= 0.0) return;
    const float3 wp = s.worldPos + g_View.worldTile.xyz;
    const float breakup = LayerNoise(wp * kBreakupFreq, 6963.0) * 0.6 + LayerNoise(wp * kBreakupFreq2, 29901.0) * 0.4;
    const float up = lerp(geoN.y, n.y, 0.5);
    // dust: settles on anything not overhanging, thin film
    const float dustW = saturate(L.y * 1.2 * saturate(up * 2.0 + 0.3) - (1.0 - breakup) * 0.4);
    albedo = lerp(albedo, g_View.coverTint.rgb, dustW * 0.8);
    roughness = lerp(roughness, 0.95, dustW);
    metallic *= 1.0 - dustW;
    // moss: upward faces, patchy, threshold drops as the amount rises
    const float mossW = saturate((up + breakup * 0.5 - (1.35 - L.z * 0.8)) * 6.0) * saturate(L.z * 4.0);
    albedo = lerp(albedo, float3(0.075, 0.13, 0.035) * (0.8 + 0.4 * breakup), mossW);
    roughness = lerp(roughness, 0.92, mossW);
    metallic *= 1.0 - mossW;
    // snow: covers from the top down; heavier snow reaches steeper faces and hides the normal map
    const float snowW = saturate((up + breakup * 0.35 - (1.2 - L.x * 1.1)) * 8.0) * saturate(L.x * 4.0);
    albedo = lerp(albedo, float3(0.86, 0.89, 0.93), snowW);
    roughness = lerp(roughness, 0.55, snowW);
    metallic *= 1.0 - snowW;
    n = normalize(lerp(n, geoN, snowW * 0.8));
}

float3 ShadeSurfaceEx(SurfaceInput s, out float3 outDiffIrr, out float4 outSssMask, out float3 outSssAlbedo)
{
    outDiffIrr   = 0.0;
    outSssMask   = 0.0;
    outSssAlbedo = 0.0;

    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    Material m = materials[s.material];
    if (s.baked)
    {
        m.baseColor.rgb = s.bakedColor.rgb;
        m.roughness     = s.bakedColor.a;
        m.metallic      = s.bakedMetallic;
        if (m.emissiveTex != kInvalidIndex) m.emissive = 0.0;  // not in the atlases
        m.baseColorTex = m.normalTex = m.mrTex = m.emissiveTex = m.thicknessTex = m.heightTex = kInvalidIndex;
    }
    // A rotating quarter of the pixels reports texture-streaming feedback each frame.
    g_StreamFeedback = ((((uint)s.pixel.x) & 1u) | ((((uint)s.pixel.y) & 1u) << 1)) == (g_View.frameIndex & 3u);
    const uint corner = ((uint)s.pixel.x >> 1) + 2u * ((uint)s.pixel.y >> 1) + (g_View.frameIndex >> 2);
    g_StreamCorner = float2(corner & 1u, (corner >> 1) & 1u) * 2.0 - 1.0;
    float2 uv = s.uv * m.uvScale;
    const float2 dx = s.uvDdx * m.uvScale, dy = s.uvDdy * m.uvScale;

    float4 baseColor = m.baseColor;
    float metallic = m.metallic;
    float roughness = m.roughness;
    const float3 geoN = normalize(s.normal) * (s.frontFace ? 1.0 : -1.0);
    const bool pomOn = (g_View.meshletFlags & kMeshletFlagPom) != 0u;
#if EYE_CODE
    const bool eyeModel = ((m.flags >> 8u) & 0xFu) == kShadingEye;
    const bool eye = eyeModel && (g_View.meshletFlags & kMeshletFlagEye) != 0u && (g_View.meshletFlags & kMeshletFlagExtendedBrdf) != 0u;
    if (eye) s_Eye = EyeAt(m, s.tangent, geoN, normalize(g_View.cameraPos.xyz - s.worldPos), uv);  // T13.2: every later tap sees the iris behind the cornea
    else if (eyeModel) m.subsurfaceRadius = 0.0;  // off: a plain ball
#else
    static const bool eyeModel = false, eye = false;
#endif

    if (SHADE_TEXTURES && (m.flags & 4u) != 0u && min(m.baseColorTex, m.emissiveTex) != kInvalidIndex) uv = SharpPixels(m.baseColorTex != kInvalidIndex ? m.baseColorTex : m.emissiveTex, uv, dx, dy);

    // T8.5 POM: shifts every later texture tap (base, MR, normal, emissive, thickness)
    if (SHADE_TEXTURES && SHADE_LAYERS && pomOn && m.heightTex != kInvalidIndex && m.heightScale > 0.0 && (m.flags & 1u) == 0u)
    {
        const float3 toCam = g_View.cameraPos.xyz - s.worldPos;
        const float dist = length(toCam);
        const float fade = saturate((kPomCutoff - dist) / (kPomCutoff - kPomFullDistance));
        if (fade > 0.0)
        {
            const float3 v = toCam / dist;
            const float3 T = normalize(s.tangent.xyz - geoN * dot(geoN, s.tangent.xyz));
            const float3 B = cross(geoN, T) * sign(s.tangent.w);
            const float3 vTS = float3(dot(v, T), dot(v, B), dot(v, geoN));
            if (vTS.z > 0.0) uv = ParallaxOcclusionUv(m, uv, dx, dy, vTS, fade);
        }
    }

    float3 groundN = geoN;
    float groundAo = 1.0;
    TerrainVtSample vt;
    if (s.terrain && TerrainVtActive() && SampleTerrainVt(s.worldPos, s.terrainDdx, s.terrainDdy, g_StreamFeedback, vt))
    {
        baseColor.rgb = vt.albedo * m.baseColor.rgb;
        roughness     = vt.roughness * saturate(m.roughness * (1.0 / 0.9));
        groundN       = vt.normal;
        groundAo      = vt.ao;
    }
    else if (s.terrain)
    {
        const GroundMaterial ground = TerrainGround(s.worldPos, geoN, s.terrainSplat, s.footprint);
        baseColor.rgb = ground.albedo * m.baseColor.rgb;
        roughness     = ground.roughness * saturate(m.roughness * (1.0 / 0.9));
        groundN       = ground.normal;
    }
    // Terrain 4-layer PBR splat shading (m.flags bit0: R=Grass, G=Rock, B=Dirt, A=Snow)
    else if ((m.flags & 1u) != 0u)
    {
        // T10.1: 4096 m periodic (worldTile), see LayerNoise
        const float3 tp = s.worldPos + g_View.worldTile.xyz;
        // T19.3: the 0.4 m detail lattice read through a hexagon (three taps, offset and turned at
        // random per hexagon), each layer mixing them by its own strength: the square checkerboard
        // of the single tap turns into an irregular mosaic. HexTiling.hlsli.
        const bool antiTile = (g_View.meshletFlags & kMeshletFlagAntiTiling) != 0u;
        static const float4 kDetailStrength = float4(1.0, 1.0, 1.0, 0.6);  // per layer: snow drifts stay smooth
        float4 detail4 = 0.86;
        if (antiTile)
        {
            const HexTaps hd = HexTiling(tp.xz * 2.5, 0.0, 0.0, 1.0, 7u, 1.0);
            float3 tap;
            [unroll] for (uint k = 0; k < 3; ++k)
            {
                float2 cell = hd.uv[k];
                cell -= 10240.0 * floor(cell / 10240.0 + 0.5);
                tap[k] = 0.86 + 0.28 * frac(sin(dot(cell, float2(12.9898, 78.233))) * 43758.5453);
            }
            const float3 wd = HexShares(hd, 1.5, 0.0.xxx);
            [unroll] for (uint i = 0; i < 4; ++i)
            {
                const float3 wi = lerp(1.0 / 3.0, wd, kDetailStrength[i]);
                detail4[i] = dot(wi / dot(wi, 1.0.xxx), tap);
            }
        }
        else
        {
            float2 cell = floor(tp.xz * 2.5);
            cell -= 10240.0 * floor(cell / 10240.0 + 0.5);
            detail4 = 0.86 + 0.28 * frac(sin(dot(cell, float2(12.9898, 78.233))) * 43758.5453);
        }
        const float3 rp = s.worldPos;  // sines: the origin's phase comes from the CPU (double), exact anywhere
        const float strata = 0.85 + 0.15 * sin(rp.y * 4.5 + sin(rp.x * 0.6 + g_View.patternPhase.x) * 2.0);
        const float3 cGrass = float3(0.18, 0.42, 0.12) * (0.9 + 0.15 * sin(rp.x * 0.9 + g_View.patternPhase.y) * cos(rp.z * 0.9 + g_View.patternPhase.z));
        const float3 cRock  = float3(0.38, 0.35, 0.31) * strata * detail4.y;
        const float3 cDirt  = float3(0.34, 0.23, 0.14) * detail4.z;
        const float3 cSnow  = float3(0.88, 0.92, 0.97);
        const float slopeRock = saturate((0.86 - geoN.y) * 5.0);
        // T8.5 height blend: per-layer relief (rock strata peaks, pebbly dirt, flat grass, drifted snow)
        const float4 lh = float4(0.30 * detail4.x, 0.55 * strata * detail4.y, 0.40 * detail4.z, 0.45);
        float4 splat = float4(0.6, 0.2, 0.15, 0.05);
        if (SHADE_TEXTURES && m.baseColorTex != kInvalidIndex)
        {
            if (antiTile)
            {
                // Two texels of the painted map per hexagon: the bilinear grid of the splat fades
                // into the average of three taps. StreamLodClamp is the finest loaded mip (a
                // MINIMUM), which SampleGrad's clamp argument keeps as one.
                // The salt is fixed: with the texture's slot the edges moved whenever another texture was loaded before it (T26.9).
                const HexTaps hs = HexTiling(s.uv, s.uvDdx, s.uvDdy, (2.0 / 128.0) / max(m.uvScale, 1e-3), 11u, 1.0);
                Texture2D<float4> t = ResourceDescriptorHeap[NonUniformResourceIndex(m.baseColorTex)];
                StreamRequest(t, m.baseColorSlot, s.uv, s.uvDdx, s.uvDdy);
                const float lodClamp = StreamLodClamp(t, m.baseColorSlot, s.uv, s.uvDdx, s.uvDdy);
                const float3 w = HexShares(hs, 2.0, 0.0.xxx);
                [branch] if (lodClamp >= 0.0)
                {
                    const float4 a = w.x > 0.004 ? t.SampleGrad(g_AnisoWrap, hs.uv[0], hs.dx[0], hs.dy[0], int2(0, 0), lodClamp) : 0.0;
                    const float4 b = w.y > 0.004 ? t.SampleGrad(g_AnisoWrap, hs.uv[1], hs.dx[1], hs.dy[1], int2(0, 0), lodClamp) : 0.0;
                    const float4 c = w.z > 0.004 ? t.SampleGrad(g_AnisoWrap, hs.uv[2], hs.dx[2], hs.dy[2], int2(0, 0), lodClamp) : 0.0;
                    [unroll] for (uint i = 0; i < 4; ++i)
                    {
                        // The T8.5 height of the layer decides how much of the tap mix it keeps.
                        const float3 wi = lerp(1.0 / 3.0, w, kDetailStrength[i] * saturate(0.35 + 1.3 * lh[i]));
                        splat[i] = dot(wi / dot(wi, 1.0.xxx), float3(a[i], b[i], c[i]));
                    }
                }
            }
            else splat = SampleMaterialTexture(m.baseColorTex, m.baseColorSlot, s.uv, s.uvDdx, s.uvDdy, splat);
        }
        float wSum = max(splat.r + splat.g + splat.b + splat.a, 1e-4);
        if (pomOn)
        {
            splat = HeightBlend(splat / wSum, lh, 0.15);
            wSum = 1.0;
        }
        float3 tCol = (cGrass * splat.r + cRock * splat.g + cDirt * splat.b + cSnow * splat.a) / wSum;
        tCol = lerp(tCol, cRock, slopeRock * 0.75);
        baseColor.rgb = tCol;
        roughness = lerp(0.88, 0.45, splat.a / wSum);
    }
    else
    {
        if (SHADE_TEXTURES && m.baseColorTex != kInvalidIndex)
        {
            baseColor *= SampleMaterialTexture(m.baseColorTex, m.baseColorSlot, uv, dx, dy, 1.0.xxxx);
        }
        if (SHADE_TEXTURES && m.mrTex != kInvalidIndex)
        {
            const float4 mr = SampleMaterialTexture(m.mrTex, m.mrSlot, uv, dx, dy, 1.0.xxxx);
            roughness *= mr.g;
            metallic *= mr.b;
        }
    }
    if (s.terrain)  // T11.6: footprints and trails
    {
        const TerrainView t = LoadTerrain();
        if (t.deformSrv != kInvalidIndex) DeformSurface(t, s.worldPos, s.terrainSplat, s.footprint, baseColor.rgb, roughness, groundN, groundAo);
    }
    roughness = clamp(roughness, 0.03, 1.0);

    float3 n = groundN;
    float normalMapVariance = 0.0;  // T17.2: the variance the normal map's mip chain removed at this scale
    if (SHADE_TEXTURES && m.normalTex != kInvalidIndex)
    {
        float3 tn = SampleMaterialTexture(m.normalTex, m.normalSlot, uv, dx, dy, float4(0.5, 0.5, 1.0, 1.0)).xyz * 2.0 - 1.0;
        tn.xy *= m.normalStrength;
        tn.z = sqrt(saturate(1.0 - dot(tn.xy, tn.xy)));
        const float3 T = normalize(s.tangent.xyz - n * dot(n, s.tangent.xyz));
        const float3 B = cross(n, T) * sign(s.tangent.w);
        n = normalize(tn.x * T + tn.y * B + tn.z * n);
        // T17.2: the same lookup one mip coarser gives the normal-map variance: the difference
        // of the two filtered normals is the detail the mip chain removed at this scale. BC5
        // stores only x and y, so the average length (the usual Toksvig variance) is not in the
        // mip; the difference of neighbouring mips is. One bilinear tap at lod + 1 (no
        // anisotropy: it is an estimate), skipped while the map is still magnified.
        if ((g_View.meshletFlags & kMeshletFlagSpecularAa) != 0u)
        {
            Texture2D<float4> nt = ResourceDescriptorHeap[NonUniformResourceIndex(m.normalTex)];
            const float lod = StreamLod(nt, dx, dy);
            const float lodClamp = StreamLodClamp(nt, m.normalSlot, uv, dx, dy);  // the finest level that is loaded
            if (lod > 0.5 && lodClamp >= 0.0)
            {
                float3 tn1 = nt.SampleLevel(g_AnisoWrap, uv, max(lod, lodClamp) + 1.0).xyz * 2.0 - 1.0;
                tn1.xy *= m.normalStrength;
                tn1.z = sqrt(saturate(1.0 - dot(tn1.xy, tn1.xy)));
                normalMapVariance = 1.5 * dot(tn - tn1, tn - tn1);  // 1.5: the finer levels add ~1/3 more
            }
        }
    }

    if (SHADE_LAYERS && m.layerWeight > 0.0)  // terrain too: its own splat snow is painted, this is weather snow
        ApplySurfaceLayers(m, s, geoN, baseColor.rgb, metallic, roughness, n);

    float3 emissive = m.emissive;
    if (SHADE_TEXTURES && m.emissiveTex != kInvalidIndex)
    {
        emissive *= SampleMaterialTexture(m.emissiveTex, m.emissiveSlot, uv, dx, dy, 0.0.xxxx).rgb;
    }

    const float3 v = normalize(g_View.cameraPos.xyz - s.worldPos);
#ifdef CUSTOM_MATERIAL_GRAPH
    EvaluateCustomMaterial(s.worldPos, n, v, uv, dx, dy, g_View.cameraPos.w, baseColor.rgb, metallic, roughness, emissive);
    roughness = clamp(roughness, 0.03, 1.0);
    metallic  = saturate(metallic);
#endif
    ApplyDecals(s, geoN, baseColor.rgb, roughness, n, emissive);

#if EYE_CODE
    if (eye) baseColor.rgb *= 1.0 - s_Eye.rim;
#endif
    float3 albedo = baseColor.rgb * s_FurCover;
    float3 f0 = lerp((0.04 * s_FurCover).xxx, albedo, metallic);
    if (SHADE_WETNESS && g_View.weatherParams.x > 0.0 && !eye)
    {
        const bool isTerrain = s.terrain || ((m.flags & 1u) != 0u);
        const bool hasHeight = SHADE_TEXTURES && !isTerrain && m.heightTex != kInvalidIndex;
        const float surfHeight = hasHeight ? SampleMaterialTexture(m.heightTex, m.heightSlot, uv, dx, dy, 0.5.xxxx).r : 0.5;
        ApplyWetness(s.worldPos, geoN, isTerrain ? 0.72 : m.porosity, surfHeight, hasHeight, albedo, roughness, metallic, f0, n);
    }

#if SHADE_MODEL >= 0
    const uint shadingModel = (uint)SHADE_MODEL;  // eyes: Subsurface
#elif !SHADE_RARE
    const uint shadingModel = (g_View.meshletFlags & kMeshletFlagExtendedBrdf) != 0u && ((m.flags >> 8u) & 0xFu) == kShadingTwoSidedFoliage ? kShadingTwoSidedFoliage : kShadingStandard;
#else
    // Read shading model from m.flags bits 8..11 (already in cache line 0) so Standard
    // materials never fetch extended parameters (bytes 80..143).
    const uint shadingModel = ((g_View.meshletFlags & kMeshletFlagExtendedBrdf) != 0u) ? (((m.flags >> 8u) & 0xFu) == kShadingEye ? kShadingSubsurface : (m.flags >> 8u) & 0xFu) : kShadingStandard;
#endif

    float3 anisoT = float3(1.0, 0.0, 0.0);
    float3 anisoB = float3(0.0, 0.0, 1.0);
#if SHADE_MODEL == 3 || SHADE_MODEL == 6
    BuildAnisoFrame(n, s.tangent, m.anisotropyRotation, anisoT, anisoB);
#elif SHADE_MODEL < 0
    if (shadingModel == kShadingAnisotropic || shadingModel == kShadingHair)
    {
        BuildAnisoFrame(n, s.tangent, m.anisotropyRotation, anisoT, anisoB);
    }
#endif

    const bool sssEnabled = (g_View.meshletFlags & kMeshletFlagSss) != 0u;
    const bool useSssPass = (shadingModel == kShadingSubsurface) && sssEnabled &&
                            ((g_View.sssFlags & 1u) != 0u) && (m.subsurfaceRadius > 1e-4) && (g_View.debugMode == 0u);
    const bool useFoliageTrans = (shadingModel == kShadingTwoSidedFoliage) && sssEnabled && (m.subsurfaceRadius > 1e-4);

    float skinMix = 0.0, skinRough = roughness, cavity = 1.0;
#if EYE_CODE
    if (eye)
    {
        n = s_Eye.n;
        f0 = 0.025.xxx;  // IOR 1.376
        roughness = skinRough = lerp(roughness, m.clearCoatRoughness, s_Eye.iris);
        m.subsurfaceRadius = max(m.subsurfaceRadius * (1.0 - s_Eye.iris), 0.012);
    }
#endif
    // T13.1 skin: a second, sharper highlight (the oil film; Weyrich 2006, d'Eon 2007 fit two lobes to measured faces),
    // tiled pores over the normal map, and cavities that keep light and highlights out of pores and folds.
    const uint detailTex = asuint(m.sheenColor.x);
    const bool skin = !eyeModel && shadingModel == kShadingSubsurface && (g_View.meshletFlags & kMeshletFlagSkin) != 0u &&
                      (m.clearCoat > 0.0 || m.sheenColor.z > 0.0 || detailTex != kInvalidIndex);
    if (skin)
    {
        f0 = 0.028.xxx;  // IOR 1.4
        skinMix = saturate(m.clearCoat);
        skinRough = clamp(roughness * m.clearCoatRoughness, 0.03, 1.0);
        if (SHADE_TEXTURES && detailTex != kInvalidIndex)
        {
            const float tile = m.anisotropyRotation;
            const float2 d = SampleMaterialTexture(detailTex, asuint(m.sheenColor.y), uv * tile, dx * tile, dy * tile, float4(0.5, 0.5, 1.0, 1.0)).xy * 2.0 - 1.0;
            const float3 T = normalize(s.tangent.xyz - n * dot(n, s.tangent.xyz));
            const float3 B = cross(n, T) * sign(s.tangent.w);
            n = normalize(n + (d.x * T + d.y * B) * m.anisotropy);
        }
    }

    float texThickness = -1.0;
    if ((useSssPass || useFoliageTrans || skin || eye) && SHADE_TEXTURES && m.thicknessTex != kInvalidIndex)
    {
        const float2 tc = SampleMaterialTexture(m.thicknessTex, m.thicknessSlot, eye ? s.uv * m.uvScale : uv, dx, dy, 1.0.xxxx).rg;
        texThickness = tc.r * 0.20;
        if (skin || eye) cavity = lerp(1.0, tc.g, saturate(m.sheenColor.z));
    }

    // T17.2: geometric specular antialiasing from the normal's screen-space variation. The
    // clear coat gets its own widening from the same geometric normal. Hair, eyes and skin keep
    // their own lobes (T13.x): widening them would change their look without being asked for.
    if ((g_View.meshletFlags & kMeshletFlagSpecularAa) != 0u && !eye && !skin && shadingModel != kShadingHair)
    {
        const float geometric = SpecularAaVariance(s.normal, s.normalDdx, s.normalDdy);
        roughness = SpecularAaRoughnessFromVariance(geometric + normalMapVariance, roughness);
        if (m.clearCoat > 0.0) m.clearCoatRoughness = SpecularAaRoughnessFromVariance(geometric + normalMapVariance, m.clearCoatRoughness);
    }

    float3 color = 0.0;
    float3 sssDiffIrr = 0.0;
    const float3 shadowPos = s.worldPos + s.toRest;
    uint cascade = 0;
    float shadow = 1.0;
    if (g_View.sunDirection.w > 0.0)
    {
        // cloud + terrain-horizon occlusion also gates transmission (VSM is replaced there by thickness)
        const float cloudSh = CloudShadow(s.worldPos) * TerrainShadow(s.worldPos);
        shadow = SunShadow(shadowPos, geoN, cascade);
        [branch] if (cascade == kVsmNoPage && any(s.toRest != 0.0)) shadow = SunShadow(s.worldPos, geoN, cascade);  // pages are asked for where the plant is seen
        if (g_View.contactShadowSrv != kInvalidIndex)  // T9.2: min() with the screen-space contact shadow (half res, bilinear upsample)
        {
            Texture2D<float> contactTex = ResourceDescriptorHeap[g_View.contactShadowSrv];
            shadow = min(shadow, contactTex.SampleLevel(g_LinearClamp, (s.pixel + 0.5) / g_View.viewport, 0));
        }
        shadow *= cloudSh;
        if (eye)
        {
            const float3 sunL = g_View.sunDirection.xyz;
            color += BrdfSpecularOnly(n, v, sunL, f0, roughness) * g_View.sunColor.rgb * shadow;
            sssDiffIrr += (DiffuseShare(n, sunL) / kPi) * g_View.sunColor.rgb * shadow;
        }
        else if (useSssPass)
        {
            const float3 sunL = g_View.sunDirection.xyz;
            color += SkinSpecular(n, v, sunL, f0, roughness, skinRough, skinMix) * g_View.sunColor.rgb * shadow;
            sssDiffIrr += (1.0 - metallic) * (saturate(dot(n, sunL)) / kPi) * g_View.sunColor.rgb * shadow;
            const float shThick = SunShadowThickness(shadowPos, geoN);
            const float thickness = texThickness >= 0.0 ? max(texThickness, shThick) : shThick;
            sssDiffIrr += EvaluateThinTransmission(n, geoN, v, sunL, metallic, m.subsurfaceColor, m.subsurfaceRadius, thickness) *
                          g_View.sunColor.rgb * cloudSh;
        }
        else if (useFoliageTrans)
        {
            const float3 sunL = g_View.sunDirection.xyz;
            const float nvSun = max(dot(n, v), 1e-4);
            const float3 FnvSun = F_Schlick(f0, nvSun);
            const float rawNl = dot(n, sunL);
            const float nl = saturate(rawNl);
            float3 spec = 0.0;
            float3 F = FnvSun;
            if (nl > 0.0)
            {
                const float3 h = normalize(v + sunL);
                const float a = roughness * roughness;
                F = F_Schlick(f0, saturate(dot(v, h)));
                spec = D_GGX(saturate(dot(n, h)), a) * V_SmithCorrelated(nvSun, nl, a) * F * nl;
            }
            const float transWeight = 0.5 * saturate(m.subsurfaceRadius);
            const float w = 0.25;
            const float wrapDiff = saturate(rawNl + w) / (kPi * (1.0 + w) * (1.0 + w));
            const float3 frontDiff = (1.0 - max(F, FnvSun)) * (1.0 - metallic) * (1.0 - transWeight) * albedo * wrapDiff;
            color += (frontDiff + spec) * g_View.sunColor.rgb * shadow;

            const float shThick = SunShadowThickness(shadowPos, geoN);
            const float thickness = texThickness >= 0.0 ? max(texThickness, shThick) : shThick;
            const float3 transIrr = EvaluateThinTransmission(n, geoN, v, sunL, metallic, m.subsurfaceColor, m.subsurfaceRadius, thickness);
            color += transIrr * (1.0 - FnvSun) * albedo * g_View.sunColor.rgb * cloudSh;
        }
        else
        {
            color += EvaluateDirectBrdf(shadingModel, m, n, anisoT, anisoB, v, g_View.sunDirection.xyz, albedo, f0, metallic, roughness) *
                     g_View.sunColor.rgb * shadow;
            if (skin) color += SkinSpecularChange(n, v, g_View.sunDirection.xyz, f0, roughness, skinRough, skinMix) * g_View.sunColor.rgb * shadow;
        }
    }
    // T7.1 moonlight: second directional light, no VSM; clouds dim it by coverage (no moon-space cloud map)
    if (g_View.moonDirection.w > 0.0 && any(g_View.moonColor.rgb > 0.0) && ((skin && useSssPass) || eye))
    {
        const float3 moon = g_View.moonColor.rgb * (1.0 - g_View.moonColor.w);
        color += SkinSpecular(n, v, g_View.moonDirection.xyz, f0, roughness, skinRough, skinMix) * moon;
        sssDiffIrr += (DiffuseShare(n, g_View.moonDirection.xyz) / kPi) * moon;
    }
    else if (g_View.moonDirection.w > 0.0 && any(g_View.moonColor.rgb > 0.0))
        color += Brdf(n, v, g_View.moonDirection.xyz, albedo, f0, metallic, roughness) * g_View.moonColor.rgb * (1.0 - g_View.moonColor.w);

    // Clustered local lights
    uint clusterLights = 0;
    if (g_View.restirSurfaceUav != kInvalidIndex)  // T9.7: the ReSTIR passes light this surface
    {
        RWTexture2D<uint2> outSurface = ResourceDescriptorHeap[g_View.restirSurfaceUav];
        RWTexture2D<float4> outAlbedo = ResourceDescriptorHeap[g_View.restirAlbedoUav];
        WRITE_PIXEL(outSurface, s.pixel, (uint2(RsPackNormal(n), RsPackFace(s.faceNormal, roughness))));
        WRITE_PIXEL(outAlbedo, s.pixel, (float4(sqrt(saturate(albedo)), metallic)));
    }
    // T26.1: ReSTIR's lights have a memory, which a strike must not have: it stays with this loop.
    const bool strikeOnly = (g_View.manyLightFlags & 1u) != 0u;
    if (g_View.clusterGridSrv != kInvalidIndex && (!strikeOnly || g_View.flashColor.w > 0.0))
    {
        StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
        StructuredBuffer<uint2> grid   = ResourceDescriptorHeap[g_View.clusterGridSrv];
        StructuredBuffer<uint> list    = ResourceDescriptorHeap[g_View.clusterIndexSrv];
        const float viewZ = mul(float4(s.worldPos, 1.0), g_View.view).z;
        const uint2 cell = grid[ClusterIndex(s.pixel, viewZ)];
        clusterLights = cell.y;
        // T9.2: ClusterCS put the cell's 4 brightest lights first (contact shadows on), so list positions 0..3 march.
        const bool localContact = g_View.contactDepthSrv != kInvalidIndex;
        for (uint k = 0; k < cell.y; ++k)
        {
            const Light L = lights[list[cell.x + k]];
            if (strikeOnly && !IsStrike(L)) continue;
            const float3 toL = L.position - s.worldPos;
            const float dist2 = max(dot(toL, toL), 1e-4);
            const float3 l = toL * rsqrt(dist2);
#if AREA_LIGHTS
            if (AreaLight(L))
            {
                AddAreaLight(L, s, m, shadingModel, n, geoN, anisoT, anisoB, v, albedo, f0, metallic, roughness, skinRough, skinMix, useSssPass, eye, texThickness, color, sssDiffIrr);
                continue;
            }
#endif
            const float window = saturate(1.0 - pow(dist2 / (L.range * L.range), 2.0));
            float atten = window * window / dist2;
            const float3 beam = L.color * LightBeam(L, s.worldPos, -l);
            if (all(beam <= 0.0)) atten = 0.0;
            // Standard BRDF is scaled by saturate(n.l): back-facing lights add nothing, so skip their VSM lookup.
            if (shadingModel == kShadingStandard && dot(n, l) <= 0.0) atten = 0.0;
            if (atten > 0.0)
            {
                // T9.1 local VSM, then T9.2: min() with the screen-space contact march for the cell's top 4 lights.
                float vis = LocalShadow(L, shadowPos, geoN);
                if (vis > 0.0 && localContact && k < 4u && dot(s.faceNormal, l) > 0.0)  // real face toward the light: no self-hit
                    vis = min(vis, LocalContactShadow(s.worldPos, L.position, uint2(s.pixel)));
                atten *= vis;
            }
            if (atten > 0.0)
            {
                if (eye)
                {
                    color += BrdfSpecularOnly(n, v, l, f0, roughness) * beam * atten;
                    sssDiffIrr += (DiffuseShare(n, l) / kPi) * beam * atten;
                }
                else if (useSssPass)
                {
                    color += SkinSpecular(n, v, l, f0, roughness, skinRough, skinMix) * beam * atten;
                    sssDiffIrr += (1.0 - metallic) * (saturate(dot(n, l)) / kPi) * beam * atten;
                    const float localThick = texThickness >= 0.0 ? texThickness : 0.05;
                    sssDiffIrr += EvaluateThinTransmission(n, geoN, v, l, metallic, m.subsurfaceColor, m.subsurfaceRadius, localThick) *
                                  beam * atten;
                }
                else
                {
                    color += EvaluateDirectBrdf(shadingModel, m, n, anisoT, anisoB, v, l, albedo, f0, metallic, roughness) * beam * atten;
                    if (skin) color += SkinSpecularChange(n, v, l, f0, roughness, skinRough, skinMix) * beam * atten;
                }
            }
        }
    }

    if (eye)
    {
        color *= cavity;
        if (!useSssPass) { color += sssDiffIrr * albedo; sssDiffIrr = 0.0; }
    }
    if (skin)
    {
        color *= cavity;                                   // with the SSS pass this is the highlight alone
        roughness = lerp(roughness, skinRough, skinMix);   // one lookup for both lobes in what follows
    }

    // Indirect diffuse (DDGI inside the probe cascades, sky light outside) + specular (RT
    // reflections when active, else the sky capture), occluded by GTAO.
    const float ambient = g_View.skyZenith.w;
    // Leaf normals follow the crown, not the leaf: one that points away from the viewer is no grazing view of a mirror.
    const float nv = shadingModel == kShadingTwoSidedFoliage ? max(abs(dot(n, v)), 0.35) : saturate(dot(n, v));
    const float3 envF = f0 + (max(1.0 - roughness, f0) - f0) * pow(1.0 - nv, 5.0);
    float ao = 1.0;
    float3 irrN = n;  // T9.3: bent normal (average unoccluded direction) when GTAO provides one
    const bool hasAo = (g_View.atmoFlags & kAtmoAo) != 0u && g_View.aoSrv != kInvalidIndex;
    const bool hasBent = hasAo && (g_View.atmoFlags & kAtmoBentNormal) != 0u;
    if (hasAo)
    {
        Texture2D<float4> aoTex = ResourceDescriptorHeap[g_View.aoSrv];
        const float4 aoSample = aoTex.Load(int3(int2(s.pixel), 0));
        ao = aoSample.x;
        if (hasBent)
        {
            // View -> world (rotation only); bend the shading normal no further than the AO says.
            const float3 bentW = mul((float3x3)g_View.view, aoSample.yzw * 2.0 - 1.0);
            const float bl2 = dot(bentW, bentW);
            if (bl2 > 1e-4) irrN = normalize(lerp(n, bentW * rsqrt(bl2), saturate(1.0 - ao)));
        }
    }
    ao *= groundAo;  // T11.2
    const bool fourProbes = shadingModel == kShadingTwoSidedFoliage && (g_View.meshletFlags & kMeshletFlagFoliageGi4) != 0u;  // T19.1
    float known;  // T26.10
    const float4 ddgi = SampleDdgi(s.worldPos, irrN, v, fourProbes, known);  // T9.5: nested cascades, premultiplied by coverage
    const float ddgiWeight = ddgi.a;
    const float3 irradiance = ddgiWeight < 0.999 ? ddgi.rgb + SkyIrradianceAt(s.worldPos, irrN) * ambient * ((1.0 - ddgiWeight) * known) : ddgi.rgb;

    float3 reflN = n;
#if SHADE_MODEL == 3 || SHADE_MODEL < 0
    if (shadingModel == kShadingAnisotropic && abs(m.anisotropy) > 1e-3)
    {
        const float3 anisoDir = m.anisotropy >= 0.0 ? anisoB : anisoT;
        const float3 anisoTan = cross(anisoDir, v);
        const float tanLen2 = dot(anisoTan, anisoTan);
        if (tanLen2 > 1e-6)
        {
            const float3 bent = normalize(cross(anisoTan * rsqrt(tanLen2), anisoDir));
            // Keep IBL normal bend <= 0.35 so sharp sky/ground horizons never fold at high |anisotropy|.
            reflN = normalize(lerp(n, bent, 0.35 * abs(m.anisotropy) * saturate(2.5 * roughness)));
        }
    }
#endif
    float3 reflected = lerp(SkyColorLod(reflect(-v, reflN), roughness) * (ambient * known), irradiance, roughness * roughness);
    float4 rtReflSample = float4(0, 0, 0, 0);
    if ((g_View.ddgiDims.w & 2u) != 0u && g_View.rtReflectionSrv != kInvalidIndex)
    {
        Texture2D<float4> rtTex = ResourceDescriptorHeap[g_View.rtReflectionSrv];
        rtReflSample = rtTex.Load(int3(int2(s.pixel), 0));
        reflected = lerp(reflected, rtReflSample.rgb, saturate(rtReflSample.a));
    }
    // T9.8: the reflection passes after the resolve trace this share; the lookup above keeps the rest.
    float reflShare = 0.0, reflRough = roughness;
    if (g_View.reflSurfaceUav != kInvalidIndex && shadingModel != kShadingCloth && (s.instFlags & 0x80000000u) == 0u)
    {
        if (shadingModel == kShadingClearCoat && m.clearCoat > 0.01) reflRough = min(roughness, clamp(m.clearCoatRoughness, 0.03, 1.0));
        reflShare = RfShare(reflRough) * g_View.rtReflectionStrength;
        reflected *= 1.0 - reflShare;
    }
    float3 reflFactor = envF * reflShare;  // no AO on it: a ray finds the occluder itself
    // Multi-bounce (Jimenez 2016) and specular occlusion (Lagarde 2014) from the AO term;
    // with bent normals, the visibility-cone vs reflection-cone intersection (Jimenez 2016).
    const float3 ma = 2.0404 * albedo - 0.3324, mb = -4.7951 * albedo + 0.6417, mc = 2.7552 * albedo + 0.6903;
    float3 aoColor = max(ao.xxx, ((ao * ma + mb) * ao + mc) * ao);
    // T9.6 short-range GI: the far field only reaches the open share of the hemisphere, the occluded share
    // shows the lit surfaces found there (replaces the multi-bounce AO colour, which guesses them).
    float3 nearIrr = 0.0;
    if (g_View.giSrv != kInvalidIndex)
    {
        Texture2D<float4> giTex = ResourceDescriptorHeap[g_View.giSrv];
        const float4 gi = giTex.Load(int3(int2(s.pixel), 0));
        aoColor = gi.aaa;
        nearIrr = gi.rgb;
    }
    if (skin || eye) aoColor *= lerp(cavity.xxx, 1.0, 0.5 * albedo);  // light bounces inside a pale fold
    const float3 indirectDiffuse = irradiance * aoColor + nearIrr;
    float specOcc = hasBent ? ConeSpecularOcclusion(irrN, reflect(-v, n), ao, roughness)
                        : hasAo   ? saturate(pow(nv + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao)
                                  : (ddgiWeight > 0.0 ? 1.0 : lerp(0.4, 1.0, shadow));
    if (skin || eye) specOcc *= cavity;
    // T11.5: leaves in the shade of a canopy do not mirror the open sky; only the sun's shadow knows of what is above the screen.
    if (shadingModel == kShadingTwoSidedFoliage && (hasBent || hasAo || ddgiWeight > 0.0)) specOcc *= lerp(0.3, 1.0, shadow);

#if SHADE_MODEL == 0
    color += indirectDiffuse * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
#elif SHADE_MODEL == 1
    {
        const float c = saturate(m.clearCoat);
        const float rc = clamp(m.clearCoatRoughness, 0.03, 1.0);
        const float coatEnvF = (0.04 + (max(1.0 - rc, 0.04) - 0.04) * pow(1.0 - nv, 5.0)) * c;
        float3 coatRefl = lerp(SkyColorLod(reflect(-v, n), rc) * (ambient * known), irradiance, rc * rc);
        coatRefl = lerp(coatRefl, rtReflSample.rgb, saturate(rtReflSample.a));
        coatRefl *= 1.0 - reflShare;
        reflFactor = (envF * (1.0 - coatEnvF) + coatEnvF) * reflShare;
        const float coatOcc = hasAo ? saturate(pow(nv + ao, exp2(-16.0 * rc - 1.0)) - 1.0 + ao) : specOcc;
        const float3 baseInd = indirectDiffuse * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
        color += baseInd * (1.0 - coatEnvF) + coatRefl * coatEnvF * coatOcc;
    }
#elif SHADE_MODEL == 2
    {
        const float sr = saturate(m.sheenRoughness);
        const float alphaS = lerp(0.20, 1.0, sr * sr);
        const float3 sc = saturate(m.sheenColor);
        const float sheenMax = max(sc.r, max(sc.g, sc.b));
        const float sheenE = SheenAlbedo(nv, alphaS);
        const float3 sheenEnv = lerp(SkyColorLod(reflect(-v, n), clamp(m.sheenRoughness, 0.2, 1.0)) * (ambient * known), irradiance, 0.5);
        color += indirectDiffuse * albedo * (1.0 - metallic) * (1.0 - sheenMax * sheenE) +
                 sheenEnv * aoColor * sc * sheenE;
    }
#elif SHADE_MODEL == 3
    color += indirectDiffuse * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
#elif SHADE_MODEL == 4
    {
        if (useSssPass)
        {
            sssDiffIrr += indirectDiffuse * (1.0 - metallic);
            color += reflected * envF * specOcc;
        }
        else
        {
            const float scatter = saturate(m.subsurfaceRadius);
            const float3 backIrr = SkyIrradiance(-n) * (ambient * known);
            const float3 sssIrr = lerp(irradiance, irradiance * 0.7 + backIrr * saturate(m.subsurfaceColor) * 0.3, 0.5 * scatter);
            color += (sssIrr * aoColor + nearIrr) * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
        }
    }
#elif SHADE_MODEL == 5
    {
        const float transWeight = 0.5 * saturate(m.subsurfaceRadius);
        const float3 backIrr = SkyIrradiance(-n) * (ambient * known);
        const float3 folIrr = lerp(irradiance, backIrr * saturate(m.subsurfaceColor), transWeight);
        color += (folIrr * aoColor + nearIrr) * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
    }
#else
    if (shadingModel == kShadingStandard || shadingModel == kShadingAnisotropic || shadingModel == kShadingHair)
    {
        color += indirectDiffuse * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
    }
    else if (shadingModel == kShadingClearCoat)
    {
        const float c = saturate(m.clearCoat);
        const float rc = clamp(m.clearCoatRoughness, 0.03, 1.0);
        const float coatEnvF = (0.04 + (max(1.0 - rc, 0.04) - 0.04) * pow(1.0 - nv, 5.0)) * c;
        float3 coatRefl = lerp(SkyColorLod(reflect(-v, n), rc) * (ambient * known), irradiance, rc * rc);
        coatRefl = lerp(coatRefl, rtReflSample.rgb, saturate(rtReflSample.a));
        coatRefl *= 1.0 - reflShare;
        reflFactor = (envF * (1.0 - coatEnvF) + coatEnvF) * reflShare;
        const float coatOcc = hasAo ? saturate(pow(nv + ao, exp2(-16.0 * rc - 1.0)) - 1.0 + ao) : specOcc;
        const float3 baseInd = indirectDiffuse * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
        color += baseInd * (1.0 - coatEnvF) + coatRefl * coatEnvF * coatOcc;
    }
    else if (shadingModel == kShadingCloth)
    {
        const float sr = saturate(m.sheenRoughness);
        const float alphaS = lerp(0.20, 1.0, sr * sr);
        const float3 sc = saturate(m.sheenColor);
        const float sheenMax = max(sc.r, max(sc.g, sc.b));
        const float sheenE = SheenAlbedo(nv, alphaS);
        const float3 sheenEnv = lerp(SkyColorLod(reflect(-v, n), clamp(m.sheenRoughness, 0.2, 1.0)) * (ambient * known), irradiance, 0.5);
        color += indirectDiffuse * albedo * (1.0 - metallic) * (1.0 - sheenMax * sheenE) +
                 sheenEnv * aoColor * sc * sheenE;
    }
    else if (shadingModel == kShadingSubsurface)
    {
        if (useSssPass)
        {
            sssDiffIrr += indirectDiffuse * (1.0 - metallic);
            color += reflected * envF * specOcc;
        }
        else
        {
            const float scatter = saturate(m.subsurfaceRadius);
            const float3 backIrr = SkyIrradiance(-n) * (ambient * known);
            const float3 sssIrr = lerp(irradiance, irradiance * 0.7 + backIrr * saturate(m.subsurfaceColor) * 0.3, 0.5 * scatter);
            color += (sssIrr * aoColor + nearIrr) * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
        }
    }
    else if (shadingModel == kShadingTwoSidedFoliage)
    {
        const float transWeight = 0.5 * saturate(m.subsurfaceRadius);
        const float3 backIrr = SkyIrradiance(-n) * (ambient * known);
        const float3 folIrr = lerp(irradiance, backIrr * saturate(m.subsurfaceColor), transWeight);
        color += (folIrr * aoColor + nearIrr) * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
    }
    else
    {
        color += indirectDiffuse * albedo * (1.0 - metallic) * (1.0 - envF) + reflected * envF * specOcc;
    }
#endif
    color += emissive;

    // Legacy distance fog (the physical atmosphere applies aerial perspective + volumetric fog later)
    if ((g_View.atmoFlags & (kAtmoPhysicalSky | kAtmoFogVolume | kAtmoAerial)) == 0u)
    {
        const float dist = length(g_View.cameraPos.xyz - s.worldPos);
        const float fog = 1.0 - exp(-dist * g_View.groundColor.w);
        reflFactor *= 1.0 - fog;
        if (useSssPass)
        {
            sssDiffIrr *= (1.0 - fog);
            color = lerp(color, g_View.fogColor.rgb * ambient, fog);
        }
        else
        {
            color = lerp(color, g_View.fogColor.rgb * ambient, fog);
        }
    }

    if (useSssPass)
    {
        outDiffIrr   = max(sssDiffIrr, 0.0);
        outSssMask   = float4(saturate(m.subsurfaceColor), saturate(m.subsurfaceRadius));
        outSssAlbedo = saturate(albedo * (1.0 - envF));
    }

    if (g_View.reflSurfaceUav != kInvalidIndex)
    {
        RWTexture2D<uint2> outRefl = ResourceDescriptorHeap[g_View.reflSurfaceUav];
        RWTexture2D<float3> outFactor = ResourceDescriptorHeap[g_View.reflFactorUav];
        WRITE_PIXEL(outRefl, s.pixel, (RfPackSurface(reflN, reflRough, mul(float4(s.worldPos, 1.0), g_View.view).z, reflShare > 0.004)));
        WRITE_PIXEL(outFactor, s.pixel, (reflFactor));
    }

    if (SHADE_DEBUG) switch (g_View.debugMode)
    {
        case 1: color = albedo; break;
        case 2: color = n * 0.5 + 0.5; break;
        case 3: color = roughness.xxx; break;
        case 16:  // T15.4: green = shaded at quarter rate. The brightness stays, the next frame decides by it.
        {
            const float3 tint = COARSE_SHADING ? float3(0.25, 1.25, 0.25) : float3(1.9, 0.6, 0.6);
            const float3 weights = float3(0.2126, 0.7152, 0.0722);
            color = dot(color, weights) * tint / dot(tint, weights);
            break;
        }
        case 4: color = metallic.xxx; break;
        case 5:
        {
            // cascade (CSM) or clipmap level (VSM)
            const float3 cc[8] = { float3(1, 0.2, 0.2), float3(0.2, 1, 0.2), float3(0.2, 0.4, 1), float3(1, 1, 0.2),
                                   float3(1, 0.3, 1), float3(0.2, 1, 1), float3(1, 0.6, 0.2), float3(0.7, 0.7, 0.7) };
            color = cc[cascade & 7] * (0.3 + 0.7 * shadow);
            break;
        }
        case 6: color = shadow.xxx; break;
        case 7:
        {
            // light complexity heat map: blue (0) -> green -> yellow -> red (>= 32 lights)
            const float t = saturate(clusterLights / 32.0);
            color = clusterLights == 0 ? float3(0.02, 0.02, 0.08) : saturate(float3(t * 2.0, 2.0 - t * 2.0, 1.0 - t * 4.0)) * (0.35 + 0.65 * albedo);
            break;
        }
        case 8: color = float3(abs(s.velocity * g_View.viewport * 0.1), 0.0); break;
        case 9: color = HashColor(s.debugId) * (0.4 + 0.6 * saturate(dot(n, v))); break;
        case 11: color = MipColor((float)s.lod) * (0.35 + 0.65 * saturate(dot(n, v))); break;
        case 10:
        {
            // texture streaming: resident mip (of the tile, T10.7) of the base colour map (red = mip 0 ... purple = 6+),
            // darkened where a finer mip is wanted than is resident; grey = not streamed.
            color = float3(0.25, 0.25, 0.25);
            if (SHADE_TEXTURES && m.baseColorTex != kInvalidIndex && m.baseColorSlot != kInvalidIndex)
            {
                Texture2D<float4> t = ResourceDescriptorHeap[NonUniformResourceIndex(m.baseColorTex)];
                const float resident = StreamLodClamp(t, m.baseColorSlot, uv, dx, dy);
                const float needed = max(StreamLod(t, dx, dy), 0.0);
                color = resident < 0.0 ? float3(0, 0, 0) : MipColor(resident);
                if (resident > floor(needed) + 0.5) color *= 0.35;
                color *= 0.45 + 0.55 * saturate(dot(n, v));
            }
            break;
        }
        case 12: color = irradiance; break;
        case 13: color = (g_View.rtReflectionSrv != kInvalidIndex) ? rtReflSample.rgb : reflected; break;
        case 14: color = ao.xxx; break;
        case 15: color = indirectDiffuse; break;
        default: break;
    }
    return color;
}

float3 ShadeSurface(SurfaceInput s)
{
    float3 d, a;
    float4 m;
    return ShadeSurfaceEx(s, d, m, a);
}

#endif
