// Acheron Engine 23.0 — GPU Compute Vertex Skinning for Dynamic DXR BLAS Refit
// Transforms rest-pose mesh vertices (96-byte Vertex stride) by entity bone palette into
// tightly-packed float3 positions (12-byte stride) ready for Hardware BLAS build/refit.

cbuffer SkinComputeCB : register(b0)
{
    uint gVertexCount;
    uint gBoneCount;
    uint gHasBones;
    uint gPad;
};

struct GpuBoneMatrix
{
    row_major float4x4 m;
};

ByteAddressBuffer                    gSrcVertices  : register(t0);
StructuredBuffer<GpuBoneMatrix>      gBones        : register(t1);
RWByteAddressBuffer                  gOutPositions : register(u0);

[numthreads(64, 1, 1)]
void CSSkinMesh(uint3 dtid : SV_DispatchThreadID)
{
    const uint vid = dtid.x;
    if (vid >= gVertexCount) return;

    const uint baseByte = vid * 96u; // sizeof(acheron::Vertex) == 96 bytes
    float3 pos = asfloat(gSrcVertices.Load3(baseByte));

    if (gHasBones != 0u && gBoneCount > 0u)
    {
        uint4  bi   = gSrcVertices.Load4(baseByte + 64u);
        float4 bw   = asfloat(gSrcVertices.Load4(baseByte + 80u));
        float  wSum = bw.x + bw.y + bw.z + bw.w;
        if (wSum > 1e-4)
        {
            const uint maxB = gBoneCount - 1u;
            row_major float4x4 skin =
                gBones[min(bi.x, maxB)].m * bw.x +
                gBones[min(bi.y, maxB)].m * bw.y +
                gBones[min(bi.z, maxB)].m * bw.z +
                gBones[min(bi.w, maxB)].m * bw.w;
            pos = mul(float4(pos, 1.0), skin).xyz;
        }
    }

    gOutPositions.Store3(vid * 12u, asuint(pos));
}
