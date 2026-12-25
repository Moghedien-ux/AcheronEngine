// Residency of streamed textures (TextureStreamer): which mip may be sampled where.
//
// Per slot, streamResidencySrv holds the finest resident mip, -1 while nothing is resident, or -2 - i for the i-th
// texture that streams 64 KiB tiles (T10.7). Its record in streamTileSrv is 8 words: first word of its cells in the
// feedback buffer, first word of its clamps in this buffer, cells in x and y, first mip of the tail (always
// resident), width, height, 0. A cell is a tile of mip 0; its clamp (one byte) is the finest mip resident there.
#ifndef ACH_TEXTURE_STREAMING_HLSLI
#define ACH_TEXTURE_STREAMING_HLSLI

#include "WorldShared.hlsli"

struct StreamTiles
{
    uint  feedback, clamps, tail;
    uint2 cells;
    float2 size;
};

float StreamResidency(uint slot)
{
    if (slot == kInvalidIndex || g_View.streamResidencySrv == kInvalidIndex) return 0.0;
    StructuredBuffer<float> residency = ResourceDescriptorHeap[g_View.streamResidencySrv];
    return residency[slot];
}

StreamTiles LoadStreamTiles(float residency)
{
    StructuredBuffer<uint> table = ResourceDescriptorHeap[g_View.streamTileSrv];
    const uint r = (uint)(-2.0 - residency + 0.5) * 8u;
    StreamTiles t;
    t.feedback = table[r];
    t.clamps   = table[r + 1];
    t.cells    = uint2(table[r + 2], table[r + 3]);
    t.tail     = table[r + 4];
    t.size     = float2(table[r + 5], table[r + 6]);
    return t;
}

uint2 StreamCell(StreamTiles t, float2 uv) { return min((uint2)(frac(uv) * float2(t.cells)), t.cells - 1u); }

uint StreamCellClamp(StreamTiles t, uint2 cell)
{
    StructuredBuffer<uint> table = ResourceDescriptorHeap[g_View.streamTileSrv];
    const uint i = cell.y * t.cells.x + cell.x;
    return (table[t.clamps + (i >> 2)] >> ((i & 3u) * 8u)) & 0xFFu;
}

// Mip the hardware picks for this footprint: the axes of the ellipse that dx, dy span (they are shorter and longer
// than dx, dy themselves when those are sheared), 16x anisotropic.
float StreamTileLod(StreamTiles t, float2 dx, float2 dy)
{
    const float2 sx = dx * t.size, sy = dy * t.size;
    const float a = dot(sx, sx), b = dot(sy, sy), c = dot(sx, sy), det = sx.x * sy.y - sx.y * sy.x;
    const float major2 = max(0.5 * (a + b + sqrt((a - b) * (a - b) + 4.0 * c * c)), 1e-12);
    return 0.5 * log2(max(max(major2 / 256.0, det * det / major2), 1e-10));
}

// Half the box in uv that a lookup can touch when it is sampled at `level` >= lod: the pixel's footprint and the
// bilinear kernel (half a texel of the coarser of the two mips blended, with a margin for rounding). A clamped
// lookup keeps its number of anisotropic taps and spaces them in texels of the coarser mip, so its footprint grows
// with the clamp (found with CheckAccessFullyMapped: without that factor it read unmapped texels at tile borders).
float2 StreamReach(StreamTiles t, float2 dx, float2 dy, float lod, float level)
{
    return 0.5 * (abs(dx) + abs(dy)) * exp2(level - max(lod, 0.0)) + exp2(floor(level)) * 2.0 / t.size;
}

// Finest mip for which every texel of the lookup is resident. The footprint is at most 16 texels of the mip it is
// sampled at, far less than a tile (128-512), so its four corners name every tile it can touch.
float StreamTileClamp(StreamTiles t, float2 uv, float2 dx, float2 dy)
{
    const float lod = StreamTileLod(t, dx, dy);
    if (lod >= (float)t.tail) return (float)t.tail;
    uint c = StreamCellClamp(t, StreamCell(t, uv));
    [loop] for (uint i = 0; i < 4 && c < t.tail; ++i)
    {
        const float2 e = StreamReach(t, dx, dy, lod, max(lod, (float)c));
        const uint2 a = StreamCell(t, uv - e), b = StreamCell(t, uv + e);
        if (all(a == b)) return (float)c;
        const uint m = max(max(StreamCellClamp(t, a), StreamCellClamp(t, b)), max(StreamCellClamp(t, uint2(a.x, b.y)), StreamCellClamp(t, uint2(b.x, a.y))));
        if (m <= c) return (float)c;
        c = m;  // coarser texels reach further: look again
    }
    return (float)t.tail;
}

// The same from the texture's own size, by the lengths of dx and dy (textures that stream whole mips).
float StreamLod(Texture2D<float4> t, float2 dx, float2 dy)
{
    uint w, h, levels;
    t.GetDimensions(0, w, h, levels);
    const float2 size = float2(w, h);
    const float2 sx = dx * size, sy = dy * size;
    const float a = dot(sx, sx), b = dot(sy, sy);
    return 0.5 * log2(max(max(max(a, b) / 256.0, min(a, b)), 1e-10));
}

// LOD clamp for SampleGrad; below 0: nothing is resident yet.
float StreamLodClamp(Texture2D<float4> t, uint slot, float2 uv, float2 dx, float2 dy)
{
    const float r = StreamResidency(slot);
    if (r > -1.5) return r;
    return StreamTileClamp(LoadStreamTiles(r), uv, dx, dy);
}

// Finest mip resident everywhere, for lookups without a footprint (ray hits); below 0: nothing is resident yet.
float StreamCoarseClamp(uint slot)
{
    const float r = StreamResidency(slot);
    return r > -1.5 ? r : (float)LoadStreamTiles(r).tail;
}

// ---- T16.7: cut-out materials (leaves, grass cards, torn sails) ----------------------------
static const uint kMaterialCutout = 8u;  // Material.flags bit3: holes where the alpha of the base colour is below a half; two-sided

// Averaging thins the alpha of a leaf out with every mip; the gain gives the far ones their area back.
float CutoutGain(float lod) { return 1.0 + 0.25 * clamp(lod, 0.0, 6.0); }

bool CutoutSolid(Material m, float2 uv, float2 dx, float2 dy)
{
    if ((m.flags & kMaterialCutout) == 0u || m.baseColorTex == kInvalidIndex) return true;
    Texture2D<float4> t = ResourceDescriptorHeap[NonUniformResourceIndex(m.baseColorTex)];
    uv *= m.uvScale;
    dx *= m.uvScale;
    dy *= m.uvScale;
    const float finest = StreamLodClamp(t, m.baseColorSlot, uv, dx, dy);
    if (finest < 0.0) return true;
    return t.SampleGrad(g_AnisoWrap, uv, dx, dy, int2(0, 0), finest).a * CutoutGain(max(StreamLod(t, dx, dy), finest)) >= 0.5;
}

#endif
