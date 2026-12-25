// =====================================================================================
// T10.6 octahedral impostors - culling and drawing (see Impostor.hlsli).
//   ImpostorArgsCS    one indirect draw per distance bucket, zero instances
//   ImpostorCullCS    one group per chunk of 64 records: swap distance, frustum, Hi-Z; survivors go
//                     to buckets by distance, so the draw runs front to back
//   ImpostorVS / PS   a screen-space rectangle at the object's nearest depth; the pixel shader finds
//                     the hit and only ever moves depth away (SV_DepthLessEqual), which keeps early-Z
//   ImpostorCardVS / PS  T16.8: the same without a depth of its own: a card in the plane of one view, so the depth test rejects
//                     what is hidden before it is shaded. Forests are many layers deep: 50 times faster. Large ones are up to
//                     three cards that share the pixels by noise.
//   ImpostorShadowCullCS / VS / PS   casters for the sun's virtual shadow map pages
// =====================================================================================
#include "Impostor.hlsli"
#include "VsmCommon.hlsli"
#include "Occlusion.hlsli"

struct CullConstants
{
    float4 planes[kMaxViews * 6];
    uint viewCount;
    uint instanceCount;
    uint maxPerView;
    uint pad0;
    uint4 viewFlags[2];
};
ConstantBuffer<CullConstants> g_Cull : register(b1);

static const uint kImpostorBuckets = 8u;       // by distance; T16.8: and as many again for the cards
static const float kImpostorOneCard = 40.0;  // diameter in pixels
static const uint kImpostorViewShift = 28u;  // list entry of a card: 0 = the object picks a view, 1 .. 3 = this one of the three nearest
static const float kImpostorBlendLod = 1.0;  // finer than this: three views per pixel

// The three nearest views; one that has next to no say leaves its share to the others.
ImpostorFrames ImpostorCardViews(float3 toCamera, ImpostorInfo info)
{
    ImpostorFrames s = ImpostorSelect(toCamera, info);
    float sum = 0.0;
    uint k;
    for (k = 0; k < 3; ++k) sum += s.weight[k] = s.weight[k] < 0.06 ? 0.0 : s.weight[k];
    for (k = 0; k < 3; ++k) s.weight[k] /= sum;
    return s;
}

// push: [1] args UAV  [2] draws  [3] vertices per instance
[numthreads(8, 1, 1)]
void ImpostorArgsCS(uint id : SV_DispatchThreadID)
{
    if (id >= PushU(2)) return;
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(1)];
    args.Store4(id * 20, uint4(id, PushU(3), 0, 0));
    args.Store(id * 20 + 16, 0);
}

// push: [1] chunks SRV  [2] chunk count  [3] record id bits (kImpostorDynamic for the per-frame list)  [4] list UAV
//       [5] args UAV  [6] list entries per bucket  [7] Hi-Z SRV (kInvalidIndex = none)  [8] Hi-Z mips  [9] stats UAV
//       [10] first chunk  [11] 1 = cards
[numthreads(64, 1, 1)]
void ImpostorCullCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint chunkId = gid.y * 1024u + gid.x;
    if (chunkId >= PushU(2)) return;
    StructuredBuffer<ImpostorChunk> chunks = ResourceDescriptorHeap[PushU(1)];
    StructuredBuffer<ImpostorGroup> groups = ResourceDescriptorHeap[g_View.impostorSrv.z];
    const ImpostorChunk c = chunks[PushU(10) + chunkId];
    if (gi >= c.count) return;
    const ImpostorGroup g = groups[c.group];
    const bool only = (g.flags & kImpostorGroupOnly) != 0u;
    const float3 cc = c.center + g.origin;
    const float cd = length(cc - g_View.cameraPos.xyz);
    if (!only && cd + c.radius < g_View.impostorParams.x * g_View.impostorParams.y * c.minRadius * g.detail) return;
    if (g.maxDistance > 0.0 && cd - c.radius > g.maxDistance) return;
    uint p;
    [unroll]
    for (p = 0; p < 6; ++p) if (dot(g_Cull.planes[p].xyz, cc) + g_Cull.planes[p].w < -c.radius) return;

    StructuredBuffer<ImpostorRecord> records = ResourceDescriptorHeap[ImpostorRecordSrv(PushU(3))];
    const ImpostorRecord r = records[c.first + gi];
    const float3 center = r.center + g.origin;
    const float dist = length(center - g_View.cameraPos.xyz);
    if (!only && ImpostorFade(dist, r.radius, g.detail) <= 0.0) return;
    if (g.maxDistance > 0.0 && dist > g.maxDistance) return;
    const float radius = r.radius * (g.wind != 0.0 ? 1.1 : 1.0);
    [unroll]
    for (p = 0; p < 6; ++p) if (dot(g_Cull.planes[p].xyz, center) + g_Cull.planes[p].w < -radius) return;
    if (PushU(7) != kInvalidIndex)
    {
        Texture2D<float> hzb = ResourceDescriptorHeap[PushU(7)];
        if (SphereOccluded(center, radius, hzb, PushU(8))) return;
    }

    // Two buckets per doubling of the distance, from 32 m (nearer ones share the first).
    const uint bucket = uint(clamp(log2(max(dist, 1.0) / 32.0) * 2.0, 0.0, float(kImpostorBuckets - 1u)));
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(5)];
    RWByteAddressBuffer list = ResourceDescriptorHeap[PushU(4)];
    RWByteAddressBuffer stats = ResourceDescriptorHeap[PushU(9)];
    uint at, ignored;
    if (PushU(11) != 0u)
    {
        // One card per view, or a single one for small objects.
        uint views = 0u;
        if (2.0 * r.radius * g_View.impostorParams.w > kImpostorOneCard * dist)
        {
            StructuredBuffer<ImpostorInfo> infos = ResourceDescriptorHeap[g_View.impostorSrv.w];
            const ImpostorFrames s = ImpostorCardViews(RotateInverse(ImpostorRotation(r.rotation), (g_View.cameraPos.xyz - center) / max(dist, 1e-3)), infos[g.info]);
            for (uint k = 0; k < 3; ++k) views |= s.weight[k] > 0.0 ? 2u << k : 0u;
        }
        else views = 1u;
        for (; views != 0u; views &= views - 1u)
        {
            args.InterlockedAdd((bucket + kImpostorBuckets) * 20 + 8, 1u, at);
            if (at >= PushU(6)) { args.InterlockedMin((bucket + kImpostorBuckets) * 20 + 8, PushU(6)); return; }
            list.Store(((bucket + kImpostorBuckets) * PushU(6) + at) * 4, (c.first + gi) | PushU(3) | (firstbitlow(views) << kImpostorViewShift));
        }
        stats.InterlockedAdd(11 * 4, 1u, ignored);
        return;
    }
    args.InterlockedAdd(bucket * 20 + 8, 1u, at);
    if (at >= PushU(6)) { args.InterlockedMin(bucket * 20 + 8, PushU(6)); return; }  // T11.3: more than the list holds
    list.Store((bucket * PushU(6) + at) * 4, (c.first + gi) | PushU(3));
    stats.InterlockedAdd(11 * 4, 1u, ignored);
}

struct ImpostorVaryings
{
    noperspective centroid float4 position : SV_Position;  // centroid: required by the conservative depth output
    float3 dir      : DIR;                      // local ray, per metre of view depth (linear on screen)
    nointerpolation float3 origin : ORIGIN;     // camera in local space
    nointerpolation uint4  id     : ID;         // record id, depth atlas SRV, views to blend, depth lookups
    nointerpolation float4 F[3]   : FRAME;      // view direction, share of the pixels / weight up to and including this view
    nointerpolation float4 U[3]   : RIGHT;      // right axis; [0].w 1 / views per axis, [1].w atlas border, [2].w view depth of the centre
    nointerpolation float2 cell[3] : CELL;      // atlas offset of the view
    nointerpolation float4 sway   : SWAY;       // ImpostorSwayParams
    nointerpolation float4 local  : LOCAL;      // sphere centre xy in mesh space, mesh-space radius, 1 / depth range of the packed depth
    nointerpolation float4 params : PARAMS;     // lod, share of pixels shown, clip z = view z * z + w
    nointerpolation float  nearZ  : NEARZ;
};

static const float2 kQuad[6] = { float2(0, 0), float2(1, 0), float2(0, 1), float2(0, 1), float2(1, 0), float2(1, 1) };

// push: [0] bucket  [1] list SRV  [2] list entries per bucket
ImpostorVaryings ImpostorVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ByteAddressBuffer list = ResourceDescriptorHeap[PushU(1)];
    const uint id = list.Load((DrawId() * PushU(2) + instanceId) * 4);
    const ImpostorObject o = LoadImpostor(id);
    const float scale = o.radius / o.info.radius;

    // Screen rectangle of the box, widened by the largest sway of its top.
    const float top = max(o.info.center.y + o.info.boxCenter.y + o.info.boxHalf.y, 0.0);
    const float3 halfExtent = o.info.boxHalf + float3(1, 0, 1) * (top * top * abs(o.group.wind) * 0.14 * 1.35);
    float2 lo = 1e9, hi = -1e9;
    float nearZ = 1e9;
    [unroll]
    for (uint c = 0; c < 8; ++c)
    {
        const float3 corner = o.info.boxCenter + halfExtent * float3((c & 1) ? 1.0 : -1.0, (c & 2) ? 1.0 : -1.0, (c & 4) ? 1.0 : -1.0);
        const float3 w = o.center + Rotate(o.rotation, corner * scale);
        const float4 clip = mul(float4(w, 1.0), g_View.viewProj);
        const float2 ndc = clip.xy / max(clip.w, g_View.cameraForward.w);
        lo = min(lo, ndc);
        hi = max(hi, ndc);
        nearZ = min(nearZ, clip.w);
    }
    lo -= g_View.invViewport * 2.0;
    hi += g_View.invViewport * 2.0;
    nearZ = max(nearZ, g_View.cameraForward.w * 1.01);

    ImpostorVaryings v;
    const float2 ndc = lerp(lo, hi, kQuad[vertexId]);
    const float depthB = mul(float4(g_View.cameraPos.xyz, 1.0), g_View.viewProj).z;
    const float depthA = mul(float4(g_View.cameraPos.xyz + g_View.cameraForward.xyz, 1.0), g_View.viewProj).z - depthB;
    v.position = float4(ndc, saturate(depthA + depthB / nearZ), 1.0);
    v.origin   = RotateInverse(o.rotation, g_View.cameraPos.xyz - o.center) / o.radius;
    v.dir      = RotateInverse(o.rotation, ImpostorViewRay(ndc)) / o.radius;
    const float3 toObject = o.center - g_View.cameraPos.xyz;
    const float dist = length(toObject);
    const float viewZ = dot(toObject, g_View.cameraForward.xyz);
    float fade = (o.group.flags & kImpostorGroupOnly) != 0u ? 1.0 : ImpostorFade(dist, o.radius, o.group.detail);
    if (o.group.maxDistance > 0.0) fade *= saturate((o.group.maxDistance - dist) / (0.1 * o.group.maxDistance));  // dissolves at the cull distance
    const float lod = ImpostorLod(o.info, o.info.tile * 0.5 * viewZ / (o.radius * g_View.impostorParams.w));
    v.params = float4(lod, fade, depthA, depthB);
    v.nearZ  = nearZ;
    // Everything the pixels of one object share. Large ones blend the three nearest views; from half the atlas resolution
    // down each pixel picks one of them, with its weight as probability, and TAA does the blending.
    const ImpostorFrames s = ImpostorSelect(normalize(v.origin), o.info);
    v.id = uint4(id, o.info.depthSrv, lod < kImpostorBlendLod || g_View.impostorParams.z == 0.0 ? 3u : 1u, lod < 2.5 ? 2u : 1u);
    float upTo = 0.0;
    [unroll]
    for (uint i = 0; i < 3; ++i)
    {
        const float3 F = ImpostorDirection(s.cell[i], o.info.frames, (o.info.flags & 1u) != 0u);
        float3 U, V;
        ImpostorBasis(F, U, V);
        upTo += s.weight[i];
        v.F[i] = float4(F, i == 2 ? 1.001 : upTo);
        v.U[i] = float4(U, i == 0 ? 1.0 / float(o.info.frames) : i == 1 ? ImpostorBorder(lod, o.info.tile) : viewZ);
        v.cell[i] = s.cell[i] / float(o.info.frames);
    }
    v.sway  = ImpostorSwayParams(o, g_View.cameraPos.w);
    v.local = float4(o.info.center.xy, o.info.radius, 1.0 / (o.radius * kImpostorDepthRange));
    return v;
}

struct ImpostorPixel
{
    uint2 vis   : SV_Target0;
    float depth : SV_DepthLessEqual;
};

ImpostorPixel ImpostorPS(ImpostorVaryings i)
{
    if (i.params.y < 1.0 && ImpostorNoise(i.position.xy, 0.0) >= i.params.y) discard;  // the mesh shows here
    // Undo the sway at the height where the ray passes the centre plane.
    const float centerT = -dot(i.origin, i.origin) / min(dot(i.dir, i.origin), -1e-6);
    const float2 atCenter = i.origin.xy + i.dir.xy * centerT;
    const float3 origin = i.origin - ImpostorSwayAt(i.sway, i.local.xy + atCenter * i.local.z);
    Texture2D<float2> depthMap = ResourceDescriptorHeap[NonUniformResourceIndex(i.id.y)];
    const float noise = ImpostorNoise(i.position.xy, 17.0);
    float a, z;
    [branch]
    if (i.id.z == 1u)
    {
        const float pick = ImpostorNoise(i.position.xy, 41.0);
        const uint f = pick < i.F[0].w ? 0u : pick < i.F[1].w ? 1u : 2u;
        const float3 F = f == 0u ? i.F[0].xyz : f == 1u ? i.F[1].xyz : i.F[2].xyz;
        const float3 U = f == 0u ? i.U[0].xyz : f == 1u ? i.U[1].xyz : i.U[2].xyz;
        const float2 cell = f == 0u ? i.cell[0] : f == 1u ? i.cell[1] : i.cell[2];
        a = ImpostorTraceView(depthMap, F, U, cell, i.U[0].w, i.U[1].w, origin, i.dir, i.params.x, i.id.w, z);
    }
    else
    {
        float sum = 0.0, from = 0.0;
        a = 0.0;
        [unroll]
        for (uint f = 0; f < 3; ++f)
        {
            const float w = i.F[f].w - from;
            from = i.F[f].w;
            if (w < 0.01) continue;
            float t;
            const float c = w * ImpostorTraceView(depthMap, i.F[f].xyz, i.U[f].xyz, i.cell[f], i.U[0].w, i.U[1].w, origin, i.dir, i.params.x, i.id.w, t);
            a   += c;
            sum += c * t;
        }
        z = a > 0.0 ? sum / a : 0.0;
    }
    if (a < 0.5 + (noise - 0.5) * 0.4) discard;
    z = max(z, i.nearZ);
    ImpostorPixel r;
    r.vis   = uint2((i.id.x & kImpostorDynamic) | ((i.id.x & ~kImpostorDynamic) + 1u), PackImpostorDepth((z - i.U[2].w) * i.local.w));
    r.depth = min(i.params.z + i.params.w / z, i.position.z);
    return r;
}

// ---- cards ------------------------------------------------------------------------------
struct ImpostorCardVaryings
{
    float4 position : SV_Position;
    float3 uv       : UV;                    // in the view; z = view depth of the card relative to the object's centre
    float2 slope    : SLOPE;                 // how far the ray moves in the view while it rises by half the depth range
    nointerpolation uint2  id     : ID;      // record id, depth atlas SRV
    nointerpolation float4 params : PARAMS;  // lod, share of pixels shown, view depth of half the depth range, 1 / depth range of the packed depth
    nointerpolation float4 cell   : CELL;    // atlas offset of the view, 1 / views per axis, border
    nointerpolation float2 share  : SHARE;   // this card's part of the noise
};

// push: [0] bucket  [1] list SRV  [2] list entries per bucket
ImpostorCardVaryings ImpostorCardVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ByteAddressBuffer list = ResourceDescriptorHeap[PushU(1)];
    const uint entry = list.Load((DrawId() * PushU(2) + instanceId) * 4), view = (entry >> kImpostorViewShift) & 3u, id = entry & ~(3u << kImpostorViewShift);
    const ImpostorObject o = LoadImpostor(id);
    const float3 toObject = o.center - g_View.cameraPos.xyz;
    const float dist = length(toObject), viewZ = dot(toObject, g_View.cameraForward.xyz);
    const ImpostorFrames s = ImpostorCardViews(RotateInverse(o.rotation, -toObject / max(dist, 1e-3)), o.info);
    ImpostorCardVaryings v;
    uint pick = view - 1u;
    if (view == 0u)  // each object keeps its draw, so a forest does not switch views all at once
    {
        const float draw = float((id * 2654435769u) >> 8) / 16777216.0;
        pick = draw < s.weight[0] ? 0u : draw < s.weight[0] + s.weight[1] ? 1u : 2u;
        v.share = float2(-1.0, 2.0);
    }
    else
    {
        const float from = pick == 0u ? 0.0 : pick == 1u ? s.weight[0] : s.weight[0] + s.weight[1];
        v.share = float2(from, pick == 2u ? 2.0 : from + s.weight[pick]);
        if (pick < 2u && v.share.y > 0.999) v.share.y = 2.0;
    }
    const float2 cell = s.cell[pick];
    const float3 F = ImpostorDirection(cell, o.info.frames, (o.info.flags & 1u) != 0u);
    float3 U, V;
    ImpostorBasis(F, U, V);

    // The box seen along the view, in sphere radii, widened by what parallax moves.
    const float3 eye = RotateInverse(o.rotation, -toObject) / o.radius;
    const float depthHalf = dot(o.info.boxHalf, abs(F)) / o.info.radius;
    const float2 tilt = float2(dot(eye, U), dot(eye, V)) / max(dot(eye, F), 0.2);
    const float2 c = float2(dot(o.info.boxCenter, U), dot(o.info.boxCenter, V)) / o.info.radius;
    const float2 h = float2(dot(o.info.boxHalf, abs(U)), dot(o.info.boxHalf, abs(V))) / o.info.radius + abs(tilt) * depthHalf;
    const float lod = ImpostorLod(o.info, o.info.tile * 0.5 * viewZ / (o.radius * g_View.impostorParams.w));
    const float border = ImpostorBorder(lod, o.info.tile);
    const float2 p = c + (kQuad[vertexId] * 2.0 - 1.0) * (h + 2.0 * border);
    const float3 local = U * p.x + V * p.y;
    const float3 w = o.center + Rotate(o.rotation, local + ImpostorSway(o, local, g_View.cameraPos.w)) * o.radius;

    v.position = mul(float4(w, 1.0), g_View.viewProj);
    // The depth test sees the card a little nearer than the middle: the foot of a rock is before its middle, too.
    const float nearer = max(v.position.w - 0.5 * depthHalf * o.radius, 0.5 * v.position.w);
    const float depthB = mul(float4(g_View.cameraPos.xyz, 1.0), g_View.viewProj).z;
    const float depthA = mul(float4(g_View.cameraPos.xyz + g_View.cameraForward.xyz, 1.0), g_View.viewProj).z - depthB;
    v.position.z = (depthA + depthB / nearer) * v.position.w;
    v.uv = float3(float2(p.x, -p.y) * 0.5 + 0.5, dot(w - o.center, g_View.cameraForward.xyz));
    const float3 up = eye - local;  // from the card to the camera
    v.slope = float2(dot(up, U), -dot(up, V)) * 0.5 / max(dot(up, F), 0.2);
    float fade = (o.group.flags & kImpostorGroupOnly) != 0u ? 1.0 : ImpostorFade(dist, o.radius, o.group.detail);
    if (o.group.maxDistance > 0.0) fade *= saturate((o.group.maxDistance - dist) / (0.1 * o.group.maxDistance));
    v.id     = uint2(id, o.info.depthSrv);
    v.params = float4(lod, fade, -o.radius * dot(normalize(toObject), g_View.cameraForward.xyz), 1.0 / (o.radius * kImpostorDepthRange));
    v.cell   = float4(cell / float(o.info.frames), 1.0 / float(o.info.frames), border);
    return v;
}

uint2 ImpostorCardPS(ImpostorCardVaryings i) : SV_Target0
{
    const float share = ImpostorNoise(i.position.xy, 41.0);
    if (share < i.share.x || share >= i.share.y) discard;
    if (i.params.y < 1.0 && ImpostorNoise(i.position.xy, 0.0) >= i.params.y) discard;
    Texture2D<float2> depthMap = ResourceDescriptorHeap[NonUniformResourceIndex(i.id.y)];
    const float lo = i.cell.w, hi = 1.0 - i.cell.w;
    float rise = depthMap.SampleLevel(g_LinearClamp, i.cell.xy + clamp(i.uv.xy, lo, hi) * i.cell.z, i.params.x).x * 2.0 - 1.0;
    const float2 uv = i.uv.xy + i.slope * rise;
    const float2 t = depthMap.SampleLevel(g_LinearClamp, i.cell.xy + clamp(uv, lo, hi) * i.cell.z, i.params.x);
    if (any(uv < 0.0) || any(uv > 1.0) || t.y < 0.5 + (ImpostorNoise(i.position.xy, 17.0) - 0.5) * 0.4) discard;
    return uint2((i.id.x & kImpostorDynamic) | ((i.id.x & ~kImpostorDynamic) + 1u), PackImpostorDepth((i.uv.z + (t.x * 2.0 - 1.0) * i.params.z) * i.params.w));
}

// ---- sun shadow casters ----------------------------------------------------------------
// Beyond the swap distance there is no mesh instance, so the impostor casts: a rectangle facing
// the light for every dirty clipmap page it touches. Nearer objects cast as meshes (Vsm.hlsl).
static const uint kVsmEntryMask = 0x3FFFFFFFu;
static const uint kImpostorToLayer = 0x80000000u;  // T16.8: this bit in a pair's page entry: drawn into the static layer
static const float kImpostorShadowBias = 0.05;  // of the radius, away from the light: atlas depth is 8 bits and blended between views

uint ImpostorShadowChunks(uint chunkSrv, uint first, uint count, uint idBits, uint gi, uint entry, uint layer, float2 lo, float2 hi, float texel)
{
    StructuredBuffer<ImpostorChunk> chunks   = ResourceDescriptorHeap[chunkSrv];
    StructuredBuffer<ImpostorGroup> groups   = ResourceDescriptorHeap[g_View.impostorSrv.z];
    StructuredBuffer<ImpostorRecord> records = ResourceDescriptorHeap[ImpostorRecordSrv(idBits)];
    RWByteAddressBuffer pairs = ResourceDescriptorHeap[PushU(3)];
    RWByteAddressBuffer args  = ResourceDescriptorHeap[PushU(4)];
    const uint level = entry / kVsmEntriesPerLevel;
    uint added = 0;
    for (uint ci = gi; ci < count; ci += 64)
    {
        const ImpostorChunk c = chunks[first + ci];
        const ImpostorGroup g = groups[c.group];
        if ((g.flags & kImpostorGroupCastShadows) == 0u) continue;
        const float3 cl = VsmLightPos(c.center + g.origin, level);
        if (any(cl.xy + c.radius < lo) || any(cl.xy - c.radius > hi)) continue;
        for (uint k = 0; k < c.count; ++k)
        {
            const ImpostorRecord r = records[c.first + k];
            const float3 center = r.center + g.origin;
            const float3 lp = VsmLightPos(center, level);
            if (any(lp.xy + r.radius < lo) || any(lp.xy - r.radius > hi) || r.radius < texel * 0.75) continue;
            if (lp.z + r.radius < g_View.vsmParams.y || lp.z - r.radius > g_View.vsmParams.z) continue;
            const float dist = length(center - g_View.cameraPos.xyz);
            if ((g.flags & kImpostorGroupOnly) == 0u && ImpostorFade(dist, r.radius, g.detail) < 1.0) continue;  // casts as a mesh
            if (g.maxDistance > 0.0 && dist > g.maxDistance) continue;
            uint at;
            args.InterlockedAdd(8, 1u, at);
            if (at >= PushU(7)) { args.InterlockedMin(8, PushU(7)); continue; }
            pairs.Store2(at * 8, uint2((c.first + k) | idBits, entry | layer));
            ++added;
        }
    }
    return added;
}

// push: [1] dirty list SRV  [2] VSM counters UAV ([7]: pairs, for the stats)  [3] pairs UAV  [4] args UAV  [5] chunks SRV
//       [6] chunk count  [7] pair capacity  [8] biome chunks SRV  [9] biome tiles SRV  [10] biome tiles
//       [11] T16.8: 1 = plants are in the static shadow layer: pages that reuse it need none, a page that builds it sends its pairs there
[numthreads(64, 1, 1)]
void ImpostorShadowCullCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    RWByteAddressBuffer counters = ResourceDescriptorHeap[PushU(2)];
    if (gid.x >= counters.Load(0)) return;
    ByteAddressBuffer dirty = ResourceDescriptorHeap[PushU(1)];
    const uint item = dirty.Load(gid.x * 4), entry = item & kVsmEntryMask, mode = item >> 30;
    if (entry >= kVsmLocalBase) return;
    if (PushU(11) != 0u && mode == 2u) return;  // kVsmModeReuse
    const uint layer = PushU(11) != 0u && mode == 1u ? kImpostorToLayer : 0u;  // kVsmModeBuild
    uint level;
    const int2 page = VsmEntryPage(entry, level);
    const float pw = VsmPageWorld(level), texel = pw / float(kVsmPageTexels);
    const float2 lo = float2(page) * pw, hi = lo + pw;

    uint added = 0;
    if (PushU(6) > 0u) added += ImpostorShadowChunks(PushU(5), 0u, PushU(6), 0u, gi, entry, layer, lo, hi, texel);
    // T11.3: the biome's tiles first, then the chunks of those that touch the page.
    if (PushU(10) > 0u)
    {
        StructuredBuffer<ImpostorChunk> tiles  = ResourceDescriptorHeap[PushU(9)];
        for (uint t = 0; t < PushU(10); ++t)
        {
            const ImpostorChunk tile = tiles[t];    // centre relative to the render origin
            const float3 tl = VsmLightPos(tile.center, level);
            if (any(tl.xy + tile.radius < lo) || any(tl.xy - tile.radius > hi)) continue;
            added += ImpostorShadowChunks(PushU(8), tile.first, tile.count, kImpostorBiome, gi, entry, layer, lo, hi, texel);
        }
    }
    if (added > 0)
    {
        uint ignored;
        counters.InterlockedAdd(7 * 4, added, ignored);
    }
}

struct ImpostorShadowVaryings
{
    noperspective centroid float4 position : SV_Position;  // centroid: required by the conservative depth output
    float4 clip     : SV_ClipDistance0;
    float3 origin   : ORIGIN;                   // local point on the plane through the centre
    nointerpolation float3 dir    : DIR;        // local light direction, per metre
    nointerpolation uint   depthSrv : ID;
    nointerpolation float2 params : PARAMS;     // lod, light-space z of the centre + bias
    // One view is enough for a shadow: the nearest. The same for every pixel, since the light is directional.
    nointerpolation float4 F      : FRAME;      // w = 1 / views per axis
    nointerpolation float4 U      : RIGHT;      // w = atlas border
    nointerpolation float2 cell   : CELL;
    nointerpolation float4 sway   : SWAY;
    nointerpolation float3 local  : LOCAL;      // sphere centre xy in mesh space, mesh-space radius
};

// push: [1] pairs SRV  [2] page table SRV  [3] 1 = this is the static layer
ImpostorShadowVaryings ImpostorShadowVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ByteAddressBuffer pairs = ResourceDescriptorHeap[PushU(1)];
    ByteAddressBuffer table = ResourceDescriptorHeap[PushU(2)];
    uint2 pair = pairs.Load2(instanceId * 8);
    const bool other = (pair.y >> 31) != PushU(3);
    pair.y &= kVsmEntryMask;
    const ImpostorObject o = LoadImpostor(pair.x);
    uint level;
    const int2 page = VsmEntryPage(pair.y, level);
    const float pw = VsmPageWorld(level);
    const float3 lc = VsmLightPos(o.center, level);
    const float2 offset = (kQuad[vertexId] * 2.0 - 1.0) * o.radius * 1.05;
    const float2 local = (lc.xy + offset - float2(page) * pw) / pw;
    const float2 pixel = float2(VsmPhysicalOrigin(table.Load(pair.y * 4) & kVsmPageMask)) + float2(local.x, 1.0 - local.y) * float(kVsmPageTexels);

    // Light axes in world space = columns of the (row-vector) light matrix.
    const float3x3 L = transpose(VsmLightRotation(level));
    ImpostorShadowVaryings v;
    v.position = float4(pixel.x / kVsmPoolWidth * 2.0 - 1.0, 1.0 - pixel.y / kVsmPoolHeight * 2.0, VsmDepth(lc.z - o.radius), 1.0);
    if (other) v.position = asfloat(0x7FC00000u).xxxx;
    v.clip     = float4(local.x, 1.0 - local.x, local.y, 1.0 - local.y);
    v.origin   = RotateInverse(o.rotation, L[0] * offset.x + L[1] * offset.y) / o.radius;
    v.dir      = RotateInverse(o.rotation, L[2]) / o.radius;
    v.depthSrv = o.info.depthSrv;
    v.params   = float2(ImpostorLod(o.info, o.info.tile * 0.5 * (pw / float(kVsmPageTexels)) / o.radius), lc.z + kImpostorShadowBias * o.radius);
    const ImpostorFrames s = ImpostorSelect(-normalize(v.dir), o.info);
    const uint best = s.weight[1] > s.weight[0] ? (s.weight[2] > s.weight[1] ? 2u : 1u) : (s.weight[2] > s.weight[0] ? 2u : 0u);
    const float3 F = ImpostorDirection(s.cell[best], o.info.frames, (o.info.flags & 1u) != 0u);
    float3 U, V;
    ImpostorBasis(F, U, V);
    v.F     = float4(F, 1.0 / float(o.info.frames));
    v.U     = float4(U, ImpostorBorder(v.params.x, o.info.tile));
    v.cell  = s.cell[best] / float(o.info.frames);
    v.sway  = ImpostorSwayParams(o, g_View.cameraPos.w);
    v.local = float3(o.info.center.xy, o.info.radius);
    return v;
}

float ImpostorShadowPS(ImpostorShadowVaryings i) : SV_DepthLessEqual
{
    Texture2D<float2> depthMap = ResourceDescriptorHeap[NonUniformResourceIndex(i.depthSrv)];
    const float3 origin = i.origin - ImpostorSwayAt(i.sway, i.local.xy + i.origin.xy * i.local.z);
    float t;
    if (ImpostorTraceView(depthMap, i.F.xyz, i.U.xyz, i.cell, i.F.w, i.U.w, origin, i.dir, i.params.x, i.params.x < 2.5 ? 2u : 1u, t) < 0.5) discard;
    return min(VsmDepth(i.params.y + t), i.position.z);
}
