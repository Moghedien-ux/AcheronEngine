#pragma once

#include <Acheron/Assets/UsdMeshLoader.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Cook Pipeline
    //
    // Turns DCC/interchange mesh data (e.g. USD) into a cooked, serialized
    // runtime asset: interleaved vertex buffer (pos/normal/uv) + index buffer +
    // bounds, with a versioned header. Round-trips through serialize/deserialize
    // so the runtime loads cooked blobs instead of source meshes.
    // ---------------------------------------------------------------------------

    struct CookedMesh
    {
        u32 version{ 1u };
        u32 vertexCount{ 0u };
        u32 indexCount{ 0u };
        Vec3 boundsMin{ Vec3::zero() };
        Vec3 boundsMax{ Vec3::zero() };
        std::vector<f32> vertices; // 8 floats per vertex: pos(3), normal(3), uv(2)
        std::vector<u32> indices;
    };

    class CookPipeline final
    {
    public:
        static constexpr u32 kMagic = 0x41434D75u; // 'ACMu'
        static constexpr u32 kVersion = 1u;

        // Cook USD mesh data (assumed triangulated) into a CookedMesh.
        static CookedMesh cookUsd(const UsdMeshData& usd);

        static std::vector<u8> serialize(const CookedMesh& mesh);
        static bool deserialize(const std::vector<u8>& bytes, CookedMesh& out);
    };
}