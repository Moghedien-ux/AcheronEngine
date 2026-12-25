// =====================================================================================
// Data layouts shared by C++ and HLSL for the GPU-driven pipeline.
// Only 4-byte scalars and float4-aligned members, so the layout is identical in C++,
// StructuredBuffers and constant buffers (GpuDrawCommand is 24 bytes on purpose: it is the
// ExecuteIndirect argument stride).
// =====================================================================================
#ifndef ACHERON_GPU_DRIVEN_SHARED_HLSLI
#define ACHERON_GPU_DRIVEN_SHARED_HLSLI
#ifdef __cplusplus
#include <cstdint>
namespace acheron::gpu
{
    using uint = std::uint32_t;
    struct float2 { float x, y; };
    struct float3 { float x, y, z; };
    struct float4 { float x, y, z, w; };
    struct float4x4 { float m[4][4]; };
#endif

    struct GpuVertex  // 32 bytes
    {
        float3 position;
        float3 normal;
        float2 uv;
    };

    struct GpuMesh  // 32 bytes
    {
        uint indexCount;
        uint firstIndex;
        uint baseVertex;
        uint pad0;
        float4 boundingSphere;  // xyz center (mesh space), w radius
    };

    struct GpuInstance  // 64 bytes; world = 3x4 affine matrix, column-vector convention
    {
        float4 worldRow0;
        float4 worldRow1;
        float4 worldRow2;
        uint meshIndex;
        uint colorRGBA8;
        float maxScale;  // largest axis scale, for bounding-sphere radius
        uint flags;
    };

    struct GpuDrawCommand  // 24 bytes — matches GfxDevice::drawIndexedIndirectSignature()
    {
        uint drawId;  // -> root constant b0[0]
        uint indexCountPerInstance;
        uint instanceCount;
        uint startIndexLocation;
        int baseVertexLocation;
        uint startInstanceLocation;
    };

    struct SceneView
    {
        float4x4 viewProj;          // camera used for rendering
        float4x4 cullViewProj;      // camera used for culling (differs when culling is frozen)
        float4x4 prevViewProj;      // camera that rendered the depth the current Hi-Z pyramid was built from
        float4 frustumPlanes[6];    // world-space planes of cullViewProj, inside: dot(p, x) >= 0
        float4 cameraPosition;      // xyz, w = time in seconds
        float4 sunDirection;        // xyz points towards the sun
        float4 sunColor;
        float4 ambientColor;
        float4 fogColorDensity;     // rgb, a = density
        float2 viewportSize;
        float2 hizSize;             // Hi-Z mip 0 size in texels
        uint hizSrv;
        uint hizMipCount;
        uint occlusionCulling;
        uint instanceCount;
        uint vertexBufferSrv;
        uint meshBufferSrv;
        uint instanceBufferSrv;
        uint frameIndex;
    };

#ifdef __cplusplus
    static_assert(sizeof(GpuVertex) == 32);
    static_assert(sizeof(GpuMesh) == 32);
    static_assert(sizeof(GpuInstance) == 64);
    static_assert(sizeof(GpuDrawCommand) == 24);
    static_assert(sizeof(SceneView) % 16 == 0);
}
#endif
#endif
