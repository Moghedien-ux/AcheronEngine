#ifndef ACHERON_WORLD_IMPOSTOR_HLSLI
#define ACHERON_WORLD_IMPOSTOR_HLSLI
// =====================================================================================
// T10.6 octahedral impostors - shared by the bake, the culling, the draw and the material resolve.
//
// Frames sit on a (hemi-)octahedral grid of directions (Brucks 2018). A pixel picks the three
// frames around the direction camera -> object and walks its ray to the depth stored in each one
// (parallax), so the three agree on a hit point; the visibility buffer stores that point's
// view depth and the resolve samples colour and normal there.
// Local space here = mesh space relative to the bounding sphere's centre, in sphere radii.
// Layouts must match Engine/Source/Render/ImpostorSystem.cpp.
// =====================================================================================
#include "WorldShared.hlsli"

struct ImpostorInfo      // 80 bytes, one per baked (mesh, material)
{
    float3 center;       // bounding sphere, mesh space
    float  radius;
    float3 boxCenter;    // bounding box relative to `center`, mesh space
    uint   frames;       // views per axis
    float3 boxHalf;
    uint   flags;        // bit0: full sphere of directions (else the upper hemisphere)
    uint   colorSrv;     // rgb base colour, a roughness
    uint   normalSrv;    // mesh-space normal, octahedral
    uint   depthSrv;     // x depth towards the frame's camera (0.5 = centre), y coverage
    float  metallic;
    float  tile;         // texels per view
    float  maxLod;
    float2 pad;
};

struct ImpostorGroup     // 48 bytes, one per foliage component or entity
{
    float3 origin;       // added to the records' centres
    uint   info;
    uint   material;
    uint   entityId;
    uint   flags;        // kImpostorGroup*
    float  wind;
    float  detail;       // scales the swap distance
    float  maxDistance;  // 0 = unlimited
    float2 pad;
};
static const uint kImpostorGroupCastShadows = 1u;
static const uint kImpostorGroupOnly        = 2u;  // no mesh behind it: drawn at every distance

struct ImpostorRecord    // 32 bytes, one per object
{
    float3 center;       // sphere centre relative to the group's origin
    float  radius;       // world-space sphere radius
    uint2  rotation;     // quaternion, 4 x snorm16
    uint   group;
    uint   pad;
};

struct ImpostorChunk     // 32 bytes, up to 64 neighbouring records
{
    float3 center;       // relative to the group's origin
    float  radius;
    uint   first;
    uint   count;
    uint   group;
    float  minRadius;    // smallest record radius
};

static const uint kImpostorVis     = 0x80000000u;  // visibility y: this pixel is an impostor, bits 0..23 = hit depth
static const uint kImpostorDynamic = 0x80000000u;  // record id / visibility x: record of the per-frame list
static const uint kImpostorBiome   = 0x40000000u;  // the same: record of the biome's pool (T11.3)
static const float kImpostorDepthRange = 1.5;      // hit depths are stored within +- this many radii of the centre
static const uint kInstanceImpostor = 8192u;       // Instance.flags bit13: fades into its impostor (detail in bits 24..31)

bool IsImpostor(uint2 vis) { return vis.x != 0u && vis.x < 0xFFFFFFFDu && (vis.y & kImpostorVis) != 0u; }  // ~0 = large terrain (T11.1), ~1 = grass (T11.4), ~2 = fur (T13.3)

// ---- swap distance and cross-fade ------------------------------------------------------
// 0 = mesh only, 1 = impostor only. Both sides compare the same noise with the same fade, so
// every pixel shows exactly one of the two.
float ImpostorFade(float dist, float radius, float detail)
{
    const float swap = g_View.impostorParams.x * radius * detail;
    return saturate((dist - swap * g_View.impostorParams.y) / (swap * (1.0 - g_View.impostorParams.y)));
}

float InstanceImpostorFade(Instance inst)
{
    if ((inst.flags & kInstanceImpostor) == 0u) return 0.0;
    const float detail = exp2((float(inst.flags >> 24) - 128.0) / 16.0);
    return ImpostorFade(length(inst.sphere.xyz - g_View.cameraPos.xyz), inst.sphere.w, detail);
}

// T16.2: share of the pixels a plant keeps at a distance from the camera plane (g_View.foliageNearFade).
float NearFoliage(float depth) { return saturate((depth - 0.75 * g_View.foliageNearFade) / max(0.25 * g_View.foliageNearFade, 1e-4)); }
bool NearFoliageInstance(Instance inst)
{
    return g_View.foliageNearFade > 0.0 && (inst.flags & 4u) != 0u && length(inst.sphere.xyz - g_View.cameraPos.xyz) - inst.sphere.w < g_View.foliageNearFade;
}

// Interleaved gradient noise (Jimenez 2014), another pattern every frame while TAA averages them.
float ImpostorNoise(float2 pixel, float offset)
{
    const float2 p = pixel + (g_View.impostorParams.z > 0.0 ? 5.588238 * float(g_View.frameIndex & 63u) : 0.0) + offset;
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// ---- directions ------------------------------------------------------------------------
float3 ImpostorDirection(float2 grid, uint frames, bool full)  // grid 0 .. frames - 1
{
    const float2 e = grid / float(frames - 1u) * 2.0 - 1.0;
    float3 d;
    if (full)
    {
        d = float3(e.x, 1.0 - abs(e.x) - abs(e.y), e.y);
        if (d.y < 0.0) d.xz = (1.0 - abs(d.zx)) * SignNotZero(d.xz);
    }
    else
    {
        const float2 p = float2(e.x + e.y, e.x - e.y) * 0.5;
        d = float3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y);
    }
    return normalize(d);
}

float2 ImpostorGrid(float3 d, uint frames, bool full)
{
    float2 e;
    if (full)
    {
        const float2 p = d.xz / max(abs(d.x) + abs(d.y) + abs(d.z), 1e-6);
        e = d.y >= 0.0 ? p : (1.0 - abs(p.yx)) * SignNotZero(p);
    }
    else
    {
        d.y = max(d.y, 0.0);  // seen from below: the horizon views
        const float2 p = d.xz / max(abs(d.x) + d.y + abs(d.z), 1e-6);
        e = float2(p.x + p.y, p.x - p.y);
    }
    return saturate(e * 0.5 + 0.5) * float(frames - 1u);
}

// Image axes of a frame: right and up, looking along -dir (left-handed, like the camera).
void ImpostorBasis(float3 dir, out float3 right, out float3 up)
{
    right = normalize(cross(abs(dir.y) > 0.999 ? float3(0, 0, 1) : float3(0, 1, 0), -dir));
    up    = cross(-dir, right);
}

struct ImpostorFrames
{
    float2 cell[3];
    float  weight[3];  // sum 1
};

ImpostorFrames ImpostorSelect(float3 toCamera, ImpostorInfo info)
{
    const float2 g = ImpostorGrid(toCamera, info.frames, (info.flags & 1u) != 0u);
    const float2 c = min(floor(g), float(info.frames) - 2.0);
    const float2 f = g - c;
    ImpostorFrames s;
    s.cell[0] = c;
    s.cell[1] = c + (f.x > f.y ? float2(1, 0) : float2(0, 1));
    s.cell[2] = c + 1.0;
    s.weight[0] = 1.0 - max(f.x, f.y);
    s.weight[1] = abs(f.x - f.y);
    s.weight[2] = min(f.x, f.y);
    return s;
}

// ---- records ---------------------------------------------------------------------------
float4 ImpostorRotation(uint2 packed)
{
    const int4 q = int4(int(packed.x << 16) >> 16, int(packed.x) >> 16, int(packed.y << 16) >> 16, int(packed.y) >> 16);
    return normalize(float4(q) / 32767.0);
}
float3 Rotate(float4 q, float3 v)
{
    const float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}
float3 RotateInverse(float4 q, float3 v) { return Rotate(float4(-q.xyz, q.w), v); }

struct ImpostorObject
{
    float3 center;       // relative to the render origin
    float  radius;
    float4 rotation;
    ImpostorGroup group;
    ImpostorInfo info;
};

uint ImpostorRecordSrv(uint id)
{
    return (id & kImpostorDynamic) != 0u ? g_View.impostorSrv.y : (id & kImpostorBiome) != 0u ? g_View.terrainSrv.w : g_View.impostorSrv.x;
}

ImpostorObject LoadImpostor(uint id)
{
    StructuredBuffer<ImpostorRecord> records = ResourceDescriptorHeap[NonUniformResourceIndex(ImpostorRecordSrv(id))];
    StructuredBuffer<ImpostorGroup> groups   = ResourceDescriptorHeap[g_View.impostorSrv.z];
    StructuredBuffer<ImpostorInfo> infos     = ResourceDescriptorHeap[g_View.impostorSrv.w];
    const ImpostorRecord r = records[id & ~(kImpostorDynamic | kImpostorBiome)];
    ImpostorObject o;
    o.group    = groups[r.group];
    o.info     = infos[o.group.info];
    o.center   = r.center + o.group.origin;
    o.radius   = r.radius;
    o.rotation = ImpostorRotation(r.rotation);
    return o;
}

// Foliage sway of a local-space point, in sphere radii (0 without wind). The mesh bends with the
// same function, so the cross-fade does not double the silhouette.
float3 ImpostorSway(ImpostorObject o, float3 p, float time)
{
    if (o.group.wind == 0.0) return 0.0;
    const float scale = o.radius / o.info.radius;
    const float3 root = o.center - Rotate(o.rotation, o.info.center * scale);
    if (o.group.wind < 0.0)  // T11.5: a tree; the trunk's part of what its mesh does
    {
        const TreeSway s = MakeTreeSway(root.xz, -o.group.wind, time);
        return RotateInverse(o.rotation, float3(s.trunk.x, 0.0, s.trunk.y)) * (TreeBend((o.info.center.y + p.y * o.info.radius) * scale) / o.radius);
    }
    if (AirShared())  // T26.3
    {
        const float4 lean = FoliageLean(root.xz, time);
        const float3 at = o.info.center + p * o.info.radius;
        return (RotateInverse(o.rotation, FoliageLeans(lean.xy, at.y, o.group.wind)) + float3(lean.z * sin(lean.w + at.x * 1.7), 0.0, 0.0) * FoliageBend(at.y, o.group.wind)) / o.info.radius;
    }
    return FoliageWindOffset(o.info.center + p * o.info.radius, root.xz, o.group.wind, time) / o.info.radius;
}

// The same sway in two parts: per object, and per point (`local` = mesh space x and y in metres).
float4 ImpostorSwayParams(ImpostorObject o, float time)
{
    if (o.group.wind == 0.0) return 0.0;
    const float3 root = o.center - Rotate(o.rotation, o.info.center * (o.radius / o.info.radius));
    if (o.group.wind < 0.0)  // T11.5: w = -(100 + scale)
    {
        const TreeSway s = MakeTreeSway(root.xz, -o.group.wind, time);
        return float4(RotateInverse(o.rotation, float3(s.trunk.x, 0.0, s.trunk.y)) / o.radius, -100.0 - o.radius / o.info.radius);
    }
    if (AirShared())
    {
        float4 lean = FoliageLean(root.xz, time);
        lean.xy *= min(1.0, 1.5 / max(length(lean.xy), 1e-3));  // the lean of a point is not capped here
        const float3 way = RotateInverse(o.rotation, float3(lean.x, 0.0, lean.y));
        return float4(way.x, lean.z, way.z, lean.w) * float4((o.group.wind * 0.14 / o.info.radius).xxx, 1.0);
    }
    const float phase = root.x * 0.73 + root.z * 0.59 + g_View.worldTile.w + time * 2.4;
    return float4(sin(phase), 0.35, cos(phase * 0.8) * 0.6, fmod(phase * 2.3, 6.2831853)) * float4((o.group.wind * 0.14 / o.info.radius).xxx, 1.0);
}
float3 ImpostorSwayAt(float4 params, float2 local)
{
    if (params.w < -50.0) return params.xyz * TreeBend(local.y * (-100.0 - params.w));
    const float h = max(local.y, 0.0);
    return float3(params.x + params.y * sin(params.w + local.x * 1.7), 0.0, params.z) * (h * h);
}

float ImpostorBorder(float lod, float tile) { return 0.5 * exp2(ceil(lod)) / tile; }  // half a texel of the coarser mip: never filter into the next view
float ImpostorLod(ImpostorInfo info, float texelsPerPixel) { return clamp(log2(max(texelsPerPixel, 1e-3)), 0.0, info.maxLod); }

float2 ImpostorAtlasUv(ImpostorInfo info, float2 cell, float2 uv, float lod)
{
    const float border = ImpostorBorder(lod, info.tile);
    return (cell + clamp(uv, border, 1.0 - border)) / float(info.frames);
}

// Ray p = origin + dir * t (local space) against one view with direction F and right axis U. Returns the coverage; t of the hit.
// `steps` depth lookups move the point from the view's centre plane onto the surface. cellUv = cell / frames.
float ImpostorTraceView(Texture2D<float2> depthMap, float3 F, float3 U, float2 cellUv, float invFrames, float border, float3 origin, float3 dir, float lod, uint steps, out float t)
{
    const float3 V = cross(-F, U);
    const float oF = dot(origin, F), dF = min(dot(dir, F), -1e-4 * length(dir));  // the ray runs against F
    const float2 oUV = float2(dot(origin, U), -dot(origin, V)) * 0.5 + 0.5, dUV = float2(dot(dir, U), -dot(dir, V)) * 0.5;
    t = -oF / dF;
    for (uint k = 0; k < steps; ++k)
    {
        const float2 uv = cellUv + clamp(oUV + dUV * t, border, 1.0 - border) * invFrames;
        t = (depthMap.SampleLevel(g_LinearClamp, uv, lod).x * 2.0 - 1.0 - oF) / dF;
    }
    const float2 uv = oUV + dUV * t;
    if (any(uv < 0.0) || any(uv > 1.0)) return 0.0;
    return depthMap.SampleLevel(g_LinearClamp, cellUv + clamp(uv, border, 1.0 - border) * invFrames, lod).y;
}

// ---- camera rays -----------------------------------------------------------------------
float3 ImpostorViewRay(float2 ndc)  // world space, 1 m of view depth long
{
    const float3 v = float3((ndc - g_View.jitter.xy) / g_View.jitter.zw, 1.0);
    return mul((float3x3)g_View.view, v);
}

uint PackImpostorDepth(float offset)  // view depth relative to the centre, in units of radius * kImpostorDepthRange
{
    return kImpostorVis | uint(saturate(offset * 0.5 + 0.5) * 16777215.0);
}

struct ImpostorSurface
{
    float3 worldPos;
    float3 prevWorldPos;  // relative to this frame's render origin
    float3 normal;
    float3 color;
    float  roughness;
    float  metallic;
    uint   material;
    uint   entityId;
};

ImpostorSurface ResolveImpostor(uint2 vis, float2 ndc)
{
    const ImpostorObject o = LoadImpostor((vis.x & kImpostorDynamic) | ((vis.x & ~kImpostorDynamic) - 1u));
    const float zc = dot(o.center - g_View.cameraPos.xyz, g_View.cameraForward.xyz);
    const float z  = zc + (float(vis.y & 0xFFFFFFu) / 16777215.0 * 2.0 - 1.0) * o.radius * kImpostorDepthRange;
    ImpostorSurface r;
    r.worldPos = g_View.cameraPos.xyz + ImpostorViewRay(ndc) * z;
    const float3 swayed = RotateInverse(o.rotation, r.worldPos - o.center) / o.radius;
    const float3 p = swayed - ImpostorSway(o, swayed, g_View.cameraPos.w);
    r.prevWorldPos = o.center + Rotate(o.rotation, p + ImpostorSway(o, p, max(g_View.cameraPos.w - g_View.deltaTime, 0.0))) * o.radius;
    if (o.group.wind == 0.0) r.prevWorldPos = r.worldPos;

    const float lod = ImpostorLod(o.info, o.info.tile * 0.5 * z / (o.radius * g_View.impostorParams.w));
    const ImpostorFrames s = ImpostorSelect(RotateInverse(o.rotation, normalize(g_View.cameraPos.xyz - o.center)), o.info);
    Texture2D<float4> colorMap  = ResourceDescriptorHeap[NonUniformResourceIndex(o.info.colorSrv)];
    Texture2D<float2> normalMap = ResourceDescriptorHeap[NonUniformResourceIndex(o.info.normalSrv)];
    Texture2D<float2> depthMap  = ResourceDescriptorHeap[NonUniformResourceIndex(o.info.depthSrv)];
    float4 color = 0.0;
    float3 n = 0.0;
    float sum = 0.0;
    [unroll]
    for (uint i = 0; i < 3; ++i)
    {
        if (s.weight[i] < 0.01) continue;
        float3 U, V;
        ImpostorBasis(ImpostorDirection(s.cell[i], o.info.frames, (o.info.flags & 1u) != 0u), U, V);
        const float2 uv = ImpostorAtlasUv(o.info, s.cell[i], float2(dot(p, U), -dot(p, V)) * 0.5 + 0.5, lod);
        const float w = s.weight[i] * (depthMap.SampleLevel(g_LinearClamp, uv, lod).y + 0.02);  // views that miss the surface say little
        color += colorMap.SampleLevel(g_LinearClamp, uv, lod) * w;
        n     += OctDecode(normalMap.SampleLevel(g_LinearClamp, uv, lod) * 2.0 - 1.0) * w;
        sum   += w;
    }
    color /= max(sum, 1e-4);
    r.normal    = Rotate(o.rotation, dot(n, n) > 1e-8 ? normalize(n) : float3(0, 1, 0));
    r.color     = color.rgb;
    r.roughness = color.a;
    r.metallic  = o.info.metallic;
    r.material  = o.group.material;
    r.entityId  = o.group.entityId;
    return r;
}

#endif
