#pragma once

#include <Acheron/Assets/Mesh.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <memory>
#include <string>
#include <vector>

namespace acheron
{
    class AssetManager;

    enum class LandscapeBrushMode : u8
    {
        Raise = 0,
        Lower,
        Smooth,
        Flatten,
        NoiseErode,
        PaintGrass,
        PaintPath,
        PaintRock,
        PaintSnow
    };

    struct LandscapeBrushSettings
    {
        LandscapeBrushMode mode{ LandscapeBrushMode::Raise };
        f32 radius{ 5.5f };
        f32 strength{ 4.5f };
        f32 flattenTargetY{ 0.0f };
    };

    class LandscapeData final
    {
    public:
        bool active{ false };
        u32 gridSize{ 129 };       // 129x129 vertices = 32,768 triangles
        f32 worldWidth{ 140.0f };
        f32 worldDepth{ 140.0f };
        std::vector<f32> heights;  // gridSize * gridSize
        std::vector<Vec4> splats;  // R=Grass, G=Path/Dirt, B=CliffRock, A=AlpineSnow

        void clear();
        void generateCitadelValley(u32 seed = 1337);
        void generateAlpinePeaks(u32 seed = 2026);
        void generateFlatMeadow(f32 width = 120.0f, f32 depth = 120.0f);

        [[nodiscard]] f32 sampleHeight(f32 worldX, f32 worldZ) const noexcept;
        [[nodiscard]] Vec3 sampleNormal(f32 worldX, f32 worldZ) const noexcept;
        [[nodiscard]] bool raycast(const Ray& ray, Vec3& outHitPoint) const noexcept;

        // Interactive viewport brush sculpting & texture layer painting
        bool applyBrush(const Vec3& hitWorldPos, const LandscapeBrushSettings& brush, f32 dt);

        // Build or rebuild GPU mesh from current heightfield & splat weights
        [[nodiscard]] std::unique_ptr<Mesh> buildMesh(const std::string& meshName = "CitadelLandscape") const;
        void rebuildAndUpload(AssetManager& assets, const std::string& meshName = "CitadelLandscape") const;
    };
}
