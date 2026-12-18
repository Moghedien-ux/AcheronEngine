// Acheron Engine 12.0 — Meshlet Mesh Shader (ms_6_5)
// Minimal mesh-shader stage: emits a single triangle from one threadgroup,
// the GPU-driven geometry path (amplification + mesh) used for virtual geometry.

struct MeshOut
{
    float4 pos : SV_Position;
};

[outputtopology("triangle")]
[numthreads(1, 1, 1)]
void MSMain(uint3 tid : SV_DispatchThreadID,
            out vertices MeshOut v[3],
            out indices uint3 idx[1])
{
    SetMeshOutputCounts(3, 1);
    v[0].pos = float4(0.0f, 0.0f, 0.0f, 1.0f);
    v[1].pos = float4(1.0f, 0.0f, 0.0f, 1.0f);
    v[2].pos = float4(0.0f, 1.0f, 0.0f, 1.0f);
    idx[0] = uint3(0u, 1u, 2u);
}