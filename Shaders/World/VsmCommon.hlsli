#ifndef ACHERON_WORLD_VSM_COMMON_HLSLI
#define ACHERON_WORLD_VSM_COMMON_HLSLI
// =====================================================================================
// Virtual shadow maps (directional light) — shared definitions.
//   * Clipmap of N levels around the camera, all with the same light rotation. Level i
//     covers E0 * 2^i metres with a 16384^2 virtual resolution (128 x 128 pages of 128^2).
//   * Page tables are toroidal: absolute page P (in light space) lives in slot P & 127, the
//     tag buffer stores P so scrolled-out pages are detected and freed.
//   * Physical pool: 8192 x 4096 D32 (64 x 32 pages), depth = reversed linear light depth.
//   * Page table entry: bit31 valid, bit30 dirty (needs rendering), bits 0..15 physical page;
//     T9.10: bit28 static casters changed since the page was rendered, bit29 static layer not filled.
// =====================================================================================
#include "WorldShared.hlsli"

static const uint  kVsmPagesPerAxis = 128;
static const uint  kVsmPageTexels   = 128;
static const uint  kVsmEntriesPerLevel = kVsmPagesPerAxis * kVsmPagesPerAxis;
static const uint  kVsmPoolPagesX   = 64;
static const uint  kVsmPoolPagesY   = 32;
static const float kVsmPoolWidth    = 8192.0;
static const float kVsmPoolHeight   = 4096.0;
static const uint  kVsmValid        = 0x80000000u;
static const uint  kVsmDirty        = 0x40000000u;
static const uint  kVsmStaticStale  = 0x20000000u;
static const uint  kVsmStaticDirty  = 0x10000000u;
static const uint  kVsmSoft         = 0x08000000u;  // T16.8: static casters changed a little (a tile arrived): drawn again when its turn comes, usable until then
static const uint  kVsmPageMask     = 0xFFFFu;

static const uint  kVsmAirLevel     = 6;   // T20.1: god rays read this level or the next: 1024 m across, texels of 6 cm, pages of 8 m
static const uint  kVsmAirOnly      = 0x80000000u;  // T20.2: this bit in a request stamp: only god rays want the page, no surface does
static const uint  kVsmAirRefresh   = 4;   // such a page follows moving leaves every 4th frame; a power of two

uint VsmLevelCount() { return uint(g_View.vsmParams.w); }

float VsmPageWorld(uint level) { return g_View.vsmParams.x * exp2(float(level)) / float(kVsmPagesPerAxis); }

// T16.5: a sun that moves turns the maps every 0.08 degrees. Drawing all levels again in that frame was a hitch, so they take their
// turns, and until then a level keeps the light space it was drawn in: everything about light space asks for the level.
bool VsmLevelOld(uint level) { return ((g_View.vsmOldLevels.x >> level) & 1u) != 0u; }

float3 VsmLightPos(float3 worldPos, uint level)
{
    if (VsmLevelOld(level)) return mul(float4(worldPos, 1.0), g_View.vsmLightOld).xyz;
    return mul(float4(worldPos, 1.0), g_View.vsmLight).xyz;
}

// The newest light space, which also chooses the level: the spaces are at most 0.3 degrees apart, a third of a page at the rim of a
// level, and VsmSelectLevel leaves one page.
float3 VsmLightPosNew(float3 worldPos) { return mul(float4(worldPos, 1.0), g_View.vsmLight).xyz; }

// A position from VsmLightPosNew in the space of a level. For the big shading passes: a branch and a second matrix cost them 0.4 ms.
float3 VsmLightPosOf(float3 lightPosNew, uint level)
{
    return lightPosNew + mul(float4(lightPosNew, 1.0), g_View.vsmTurn).xyz * float((g_View.vsmOldLevels.x >> level) & 1u);
}

float3x3 VsmLightRotation(uint level) { return VsmLevelOld(level) ? (float3x3)g_View.vsmLightOld : (float3x3)g_View.vsmLight; }

int2 VsmCenterPage(uint level) { return int2(floor((VsmLevelOld(level) ? g_View.vsmCameraOld.xy : g_View.vsmCamera.xy) / VsmPageWorld(level))); }

// T10.1: shader light space is relative to an anchor (whole coarsest-level pages, see WorldRenderer.cpp), so the page
// coordinates shaders compute are anchor-relative; slots and tags use absolute pages = relative + this offset.
static const uint kVsmMaxLevel = 9;  // kVsmLevels - 1 (C++)
int2 VsmAnchorPages(uint level) { return g_View.vsmAnchor.xy * int(1u << (kVsmMaxLevel - min(level, kVsmMaxLevel))); }

uint VsmEntry(uint level, int2 page)
{
    const uint2 s = uint2(page + VsmAnchorPages(level)) & (kVsmPagesPerAxis - 1);  // toroidal (works for negatives)
    return level * kVsmEntriesPerLevel + s.y * kVsmPagesPerAxis + s.x;
}

uint VsmTag(uint level, int2 page)
{
    const int2 a = page + VsmAnchorPages(level);
    return (uint(a.x) & 0xFFFFu) | (uint(a.y) << 16);
}

// Absolute page currently mapped to an entry (the window is [center - 64, center + 63]).
int2 VsmEntryPage(uint entry, out uint level)
{
    level = entry / kVsmEntriesPerLevel;
    const uint slot = entry % kVsmEntriesPerLevel;
    const int2 s = int2(slot % kVsmPagesPerAxis, slot / kVsmPagesPerAxis);
    const int2 base = VsmCenterPage(level) - int(kVsmPagesPerAxis / 2);  // anchor-relative
    return base + int2(uint2(s - base - VsmAnchorPages(level)) & (kVsmPagesPerAxis - 1));
}

uint2 VsmPhysicalOrigin(uint physicalPage)
{
    return uint2(physicalPage % kVsmPoolPagesX, physicalPage / kVsmPoolPagesX) * kVsmPageTexels;
}

// Reversed linear depth in [0, 1] (closer to the light = larger).
float VsmDepth(float lightZ)
{
    return saturate((g_View.vsmParams.z - lightZ) / (g_View.vsmParams.z - g_View.vsmParams.y));
}

// Finest level whose texels are no larger than the pixel footprint at this position and
// whose window still contains the point (with a one-page margin for filtering).
bool VsmSelectLevel(float3 worldPos, float3 lightPosNew, out uint level)
{
    const float dist = length(worldPos - g_View.cameraPos.xyz);
    const float pixelWorld = dist * 2.0 / (g_View.jitter.w * g_View.viewport.y) * g_View.vsmPixelScale;
    const float texel0 = g_View.vsmParams.x / float(kVsmPagesPerAxis * kVsmPageTexels);
    level = uint(max(floor(log2(max(pixelWorld / texel0, 1e-6))), 0.0));
    for (; level < VsmLevelCount(); ++level)
    {
        const int2 d = int2(floor(lightPosNew.xy / VsmPageWorld(level))) - int2(floor(g_View.vsmCamera.xy / VsmPageWorld(level)));
        if (all(d >= -int(kVsmPagesPerAxis / 2) + 1) && all(d <= int(kVsmPagesPerAxis / 2) - 2)) return true;
    }
    return false;
}

// ---- T9.1 local lights (spot = 1 face, point = 6 cube faces) -----------------------------
// Entries after the sun clipmap: [slot][face][mip 16^2, 8^2, 4^2, 2^2 pages] = 340 per face.
// Face virtual resolution 2048^2 at mip 0. Depth = reversed linear distance / range.
// Must match kVsmLocal* in WorldRenderer.cpp.
static const uint kVsmSunEntries          = 10 * kVsmEntriesPerLevel;  // == kVsmEntries (C++)
static const uint kVsmLocalBase           = kVsmSunEntries;
static const uint kVsmLocalSlots          = 64;
static const uint kVsmLocalFaces          = 6;
static const uint kVsmLocalMips           = 4;
static const uint kVsmLocalPages0         = 16;   // pages per axis at mip 0
static const uint kVsmLocalEntriesPerFace = 340;  // 256 + 64 + 16 + 4
static const uint kVsmLocalEntries        = kVsmLocalSlots * kVsmLocalFaces * kVsmLocalEntriesPerFace;
static const uint kVsmNoShadowSlot        = 0xFFFFFFFFu;

struct LocalShadowView  // 48 bytes, == GpuLocalShadowView (C++)
{
    float3 position;
    float  range;
    float3 forward;     // spot axis (unused for point lights)
    float  tanHalfFov;  // spot: tan(outer cone angle); point: 1 (90 degree faces)
    float3 up;          // spot face up, orthogonal to forward
    uint   faces;       // 1 spot, 6 point, 0 = slot unused
};

uint VsmLocalMipOffset(uint mip) { return mip == 0 ? 0 : mip == 1 ? 256 : mip == 2 ? 320 : 336; }
uint VsmLocalPagesPerAxis(uint mip) { return kVsmLocalPages0 >> mip; }

uint VsmLocalEntry(uint slot, uint face, uint mip, uint2 page)
{
    return kVsmLocalBase + (slot * kVsmLocalFaces + face) * kVsmLocalEntriesPerFace
         + VsmLocalMipOffset(mip) + page.y * VsmLocalPagesPerAxis(mip) + page.x;
}

bool VsmIsLocalEntry(uint entry) { return entry >= kVsmLocalBase; }

void VsmLocalDecode(uint entry, out uint slot, out uint face, out uint mip, out uint2 page)
{
    const uint e = entry - kVsmLocalBase;
    const uint f = e / kVsmLocalEntriesPerFace;
    uint r = e % kVsmLocalEntriesPerFace;
    slot = f / kVsmLocalFaces;
    face = f % kVsmLocalFaces;
    mip = r >= 336 ? 3 : r >= 320 ? 2 : r >= 256 ? 1 : 0;
    r -= VsmLocalMipOffset(mip);
    const uint n = VsmLocalPagesPerAxis(mip);
    page = uint2(r % n, r / n);
}

// Cube face by major axis of (worldPos - light): 0 +x, 1 -x, 2 +y, 3 -y, 4 +z, 5 -z.
uint VsmLocalCubeFace(float3 d)
{
    const float3 a = abs(d);
    if (a.x >= a.y && a.x >= a.z) return d.x >= 0.0 ? 0 : 1;
    if (a.y >= a.z) return d.y >= 0.0 ? 2 : 3;
    return d.z >= 0.0 ? 4 : 5;
}

void VsmLocalFaceBasis(LocalShadowView v, uint face, out float3 fwd, out float3 up)
{
    if (v.faces == 1) { fwd = v.forward; up = v.up; return; }
    // Arithmetic, not a dynamically indexed static array (that lowers to scratch memory per call).
    // fwd: +x -x +y -y +z -z; up: +y, except the y faces: +y -> -z, -y -> +z.
    const uint axis = face >> 1;
    const float s = (face & 1) ? -1.0 : 1.0;
    fwd = float3(axis == 0, axis == 1, axis == 2) * s;
    up = axis == 1 ? float3(0, 0, -s) : float3(0, 1, 0);
}

// Face uv in [0,1] (x right, y down) and view depth z along the face axis; uvDepth.z = reversed
// perspective depth kVsmLocalNear / z (exact under rasterizer interpolation; 1 at the near plane,
// -> 0 far away). Returns false behind the face / outside the cone.
static const float kVsmLocalNear = 0.05;

bool VsmLocalProject(LocalShadowView v, uint face, float3 worldPos, out float3 uvDepth)
{
    float3 fwd, up;
    VsmLocalFaceBasis(v, face, fwd, up);
    const float3 right = cross(up, fwd);  // left-handed, matches the engine's LookTo
    const float3 d = worldPos - v.position;
    const float z = dot(d, fwd);
    const float2 ndc = float2(dot(d, right), dot(d, up)) / (max(z, 1e-4) * v.tanHalfFov);
    uvDepth = float3(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, kVsmLocalNear / max(z, kVsmLocalNear));
    return z > kVsmLocalNear && all(abs(ndc) <= 1.0) && dot(d, d) < v.range * v.range;
}

// Face-space coordinates (right, up, forward) of a world point.
float3 VsmLocalViewPos(LocalShadowView v, uint face, float3 worldPos)
{
    float3 fwd, up;
    VsmLocalFaceBasis(v, face, fwd, up);
    const float3 d = worldPos - v.position;
    return float3(dot(d, cross(up, fwd)), dot(d, up), dot(d, fwd));
}

LocalShadowView VsmLocalView(uint slot)
{
    StructuredBuffer<LocalShadowView> views = ResourceDescriptorHeap[g_View.localShadowViewSrv];
    return views[slot];
}

uint VsmLocalFaceOf(LocalShadowView v, float3 worldPos) { return v.faces == 1 ? 0 : VsmLocalCubeFace(worldPos - v.position); }

// World size of one virtual texel at face depth z on mip `mip` (2048 texels across 2 tanHalfFov at mip 0).
float VsmLocalTexelWorld(LocalShadowView v, float z, uint mip)
{
    return 2.0 * z * v.tanHalfFov / float((kVsmLocalPages0 * kVsmPageTexels) >> mip);
}

// Pool pressure (T9.1): local texels target ~2 render pixels, not 1; 64 point lights at
// 1715x965 otherwise fill all 2048 pool pages. Mark and sample share this, so they stay in sync.
static const float kVsmLocalMipBias = 1.0;

// Finest mip whose texels are no smaller than kVsmLocalMipBias-scaled camera pixel footprint at worldPos.
uint VsmLocalSelectMip(LocalShadowView v, float3 worldPos, float z)
{
    const float pixelWorld = length(worldPos - g_View.cameraPos.xyz) * 2.0 / (g_View.jitter.w * g_View.viewport.y);
    const float ratio = pixelWorld / max(VsmLocalTexelWorld(v, z, 0), 1e-6);
    return uint(clamp(floor(log2(max(ratio, 1e-6)) + kVsmLocalMipBias), 0.0, float(kVsmLocalMips - 1)));
}

// Conservative sphere test against the frustum of one local page (face-space planes through the light).
bool VsmLocalSphereInPage(LocalShadowView v, uint face, uint mip, uint2 page, float3 center, float r)
{
    const float3 p = VsmLocalViewPos(v, face, center);
    if (p.z + r < kVsmLocalNear || length(p) - r > v.range) return false;
    const float n = float(VsmLocalPagesPerAxis(mip));
    const float2 uvLo = float2(page) / n, uvHi = (float2(page) + 1.0) / n;
    const float x0 = (uvLo.x * 2.0 - 1.0) * v.tanHalfFov, x1 = (uvHi.x * 2.0 - 1.0) * v.tanHalfFov;
    const float y0 = (1.0 - uvHi.y * 2.0) * v.tanHalfFov, y1 = (1.0 - uvLo.y * 2.0) * v.tanHalfFov;
    // Plane x = a z: signed distance (x - a z) / sqrt(1 + a^2).
    if ((p.x - x1 * p.z) * rsqrt(1.0 + x1 * x1) > r) return false;
    if ((x0 * p.z - p.x) * rsqrt(1.0 + x0 * x0) > r) return false;
    if ((p.y - y1 * p.z) * rsqrt(1.0 + y1 * y1) > r) return false;
    if ((y0 * p.z - p.y) * rsqrt(1.0 + y0 * y0) > r) return false;
    return true;
}

// Entry-count bound for the Free/Alloc passes (local entries are appended after the sun's).
static const uint kVsmTotalEntries = kVsmLocalBase + kVsmLocalEntries;

#endif
