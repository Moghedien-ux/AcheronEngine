#pragma once

#include <Acheron/Assets/Mesh.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <cstdint>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Lightmap UV Atlas & Irradiance Baker
    //
    // Offline lighting tooling:
    //   * unwrap(): generate non-overlapping per-triangle lightmap UV charts and
    //     shelf-pack them into a power-of-two atlas with texel padding.
    //   * bakeVertexIrradiance(): CPU hemisphere-integrated sky + sun visibility
    //     bake against a triangle BVH (the same visibility signal a lightmap or
    //     a runtime GI probe samples).
    //
    // Pure CPU + deterministic (Hammersley sampling), so bakes are reproducible
    // between the editor and the cook pipeline.
    // ---------------------------------------------------------------------------

    struct LightmapAtlas
    {
        std::vector<Vec2> texcoords; // per-vertex UV, indexed like the source vertices
        u32  width{ 0 };
        u32  height{ 0 };
        u32  padding{ 0 };
        u32  chartCount{ 0 };

        [[nodiscard]] bool valid() const noexcept
        {
            return width > 0 && height > 0 && texcoords.size() * 3u >= chartCount;
        }
    };

    struct LightmapBakeOptions
    {
        u32  atlasResolution{ 1024 };
        u32  padding{ 4 };
        u32  hemisphereSamples{ 48 };
        f32  maxRayDistance{ 500.0f };
        Vec3 skyColor{ 0.42f, 0.55f, 0.78f };
        Vec3 sunColor{ 1.0f, 0.94f, 0.82f };
        Vec3 sunDirection{ 0.35f, 0.82f, 0.45f }; // points toward the sun
        f32  sunIntensity{ 3.2f };
        f32  normalBias{ 0.05f };
    };

    class LightmapBaker final
    {
    public:
        // Generate lightmap UVs for every vertex. Each triangle receives its own
        // chart; charts are packed into a square power-of-two atlas.
        [[nodiscard]] static LightmapAtlas unwrap(
            const std::vector<Vertex>& vertices,
            const std::vector<u32>&    indices,
            const LightmapBakeOptions& options);

        // Bake per-vertex irradiance (RGB) using cosine-weighted hemisphere rays
        // against the mesh itself for occlusion + a directional sun visibility term.
        [[nodiscard]] static std::vector<Vec3> bakeVertexIrradiance(
            const std::vector<Vertex>& vertices,
            const std::vector<u32>&    indices,
            const LightmapBakeOptions& options);

        // Bilinearly resolve a baked per-vertex irradiance into a lightmap texel
        // grid using the atlas UVs (CPU preview / software lightmap).
        [[nodiscard]] static std::vector<Vec3> bakeLightmapImage(
            const LightmapAtlas&       atlas,
            const std::vector<Vertex>& vertices,
            const std::vector<u32>&    indices,
            const std::vector<Vec3>&   vertexIrradiance,
            const LightmapBakeOptions& options);
    };
}