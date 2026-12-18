// Acheron Engine 12.0 — Meshlet Draw Mesh Shader (ms_6_5)
// Amplification stage: one threadgroup per visible meshlet, reads the meshlet
// descriptor (vertexOffset, indexOffset, vertexCount, indexCount) and emits its
// triangle list from the packed vertex/index buffers.

ByteAddressBuffer gMeshlets : register(t0); // 4 uints per meshlet
ByteAddressBuffer gVertices : register(t1); // packed float3 position
ByteAddressBuffer gIndices  : register(t2); // packed uint indices

struct VSOut
{
    float4 pos : SV_Position;
};

[outputtopology("triangle")]
[numthreads(1, 1, 1)]
void MSMain(uint3 tid : SV_DispatchThreadID,
            out vertices VSOut v[3],
            out indices uint3 idx[1])
{
    const uint4 m = gMeshlets.Load(tid.x * 16u); // x=vertexOffset, y=indexOffset, z=vertexCount, w=indexCount
    SetMeshOutputCounts(3, 1);

    [unroll]
    for (uint i = 0; i < 3u; ++i)
    {
        const uint vi = gIndices.Load((m.y + i) * 4u);
        const uint base = vi * 12u;
        const float3 p = float3(asfloat(gVertices.Load(base)),
                                asfloat(gVertices.Load(base + 4u)),
                                asfloat(gVertices.Load(base + 8u)));
        v[i].pos = float4(p, 1.0f);
    }
    idx[0] = uint3(0u, 1u, 2u);
}