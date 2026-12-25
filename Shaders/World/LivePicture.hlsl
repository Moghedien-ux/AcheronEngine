// T26.9: live pictures (LivePictures.cpp): films from the decoder's NV12 to RGB, pictures of cameras and stages into their texture, mip maps.
// The texture is read as sRGB and written as plain bytes, so everything here ends with display values.
#include "../Gfx/GfxBindless.hlsli"

float3 ToLinear(float3 c) { return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4)); }
float3 ToDisplay(float3 c) { return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055); }

uint ByteAt(ByteAddressBuffer b, uint at) { return (b.Load(at & ~3u) >> ((at & 3u) * 8u)) & 0xffu; }

// push: [1] bytes SRV  [2] target UAV  [3] width  [4] height  [5] bit 0: BT.601, bit 1: full range
[numthreads(8, 8, 1)]
void FilmCS(uint3 id : SV_DispatchThreadID)
{
    const uint w = PushU(3), h = PushU(4), flags = PushU(5);
    if (id.x >= w || id.y >= h) return;
    ByteAddressBuffer b = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> target = ResourceDescriptorHeap[PushU(2)];
    const float y = float(ByteAt(b, id.y * w + id.x)) / 255.0;
    // Colour lies on every second pixel to the right (at the even ones) and between two rows.
    const float2 at = float2(id.x * 0.5, (id.y + 0.5) * 0.5 - 0.5);
    const int2 p = int2(floor(at)), last = int2(w / 2 - 1, h / 2 - 1);
    const float2 f = at - p;
    float2 c = 0.0;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        const int2 o = int2(i & 1, i >> 1);
        const uint2 q = uint2(clamp(p + o, int2(0, 0), last));
        const uint a = w * h + q.y * w + q.x * 2;
        const float2 s = lerp(1.0 - f, f, float2(o));
        c += float2(ByteAt(b, a), ByteAt(b, a + 1)) * (s.x * s.y / 255.0);
    }
    const bool full = (flags & 2) != 0;
    const float l = full ? y : (y - 16.0 / 255.0) * (255.0 / 219.0);
    const float2 uv = (c - 128.0 / 255.0) * (full ? 1.0 : 255.0 / 224.0);
    const float3 rgb = (flags & 1) != 0 ? float3(l + 1.402 * uv.y, l - 0.344136 * uv.x - 0.714136 * uv.y, l + 1.772 * uv.x)
                                        : float3(l + 1.5748 * uv.y, l - 0.187324 * uv.x - 0.468124 * uv.y, l + 1.8556 * uv.x);
    target[id.xy] = float4(saturate(rgb), 1.0);
}

// push: [1] picture SRV  [2] target UAV  [3] width  [4] height  [5] pixels of the picture for one of the target, to each side
[numthreads(8, 8, 1)]
void TakeCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(3) || id.y >= PushU(4)) return;
    Texture2D<float4> picture = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> target = ResourceDescriptorHeap[PushU(2)];
    const uint n = max(PushU(5), 1u);
    float4 sum = 0.0;
    for (uint y = 0; y < n; ++y)
        for (uint x = 0; x < n; ++x)
        {
            const float4 c = picture.Load(int3(id.xy * n + uint2(x, y), 0));
            sum += float4(ToLinear(c.rgb) * c.a, c.a);
        }
    target[id.xy] = float4(sum.a > 0.0 ? ToDisplay(sum.rgb / sum.a) : 0.0, sum.a / float(n * n));
}

// push: [1] finer level UAV  [2] target UAV  [3] width  [4] height of the target  [5] width  [6] height of the finer one
[numthreads(8, 8, 1)]
void MipCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(3) || id.y >= PushU(4)) return;
    RWTexture2D<float4> finer = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> target = ResourceDescriptorHeap[PushU(2)];
    const uint2 last = uint2(PushU(5), PushU(6)) - 1;
    float4 sum = 0.0;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        const float4 c = finer[min(id.xy * 2 + uint2(i & 1, i >> 1), last)];
        sum += float4(ToLinear(c.rgb) * c.a, c.a);
    }
    target[id.xy] = float4(sum.a > 0.0 ? ToDisplay(sum.rgb / sum.a) : 0.0, sum.a * 0.25);
}
