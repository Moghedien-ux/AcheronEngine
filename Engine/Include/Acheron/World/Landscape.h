#pragma once

#include <Acheron/Assets/Mesh.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <deque>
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
        HydraulicErode,
        RampRoad,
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
        f32 falloff{ 1.6f };
        bool rampHasStart{ false };
        Vec3 rampStartPos{ 0.0f };
    };

    class LandscapeData final
    {
    public:
        bool active{ false };
        u32 gridSize{ 129 };       // 129x129 vertices = 32,768 triangles
        f32 worldWidth{ 140.0f };
        f32 worldDepth{ 140.0f };
        std::vector<f32> heights;  // gridSize * gridSize
        std::vector<Vec4> splats;  // R=Grass, G=Cobble/Path, B=CliffRock, A=AlpineSnow

        void clear();
        void generateCitadelValley(u32 seed = 1337);
        void generateAlpinePeaks(u32 seed = 2026);
        void generateFlatMeadow(f32 width = 120.0f, f32 depth = 120.0f);

        [[nodiscard]] f32 sampleHeight(f32 worldX, f32 worldZ) const noexcept;
        [[nodiscard]] Vec3 sampleNormal(f32 worldX, f32 worldZ) const noexcept;
        [[nodiscard]] bool raycast(const Ray& ray, Vec3& outHitPoint) const noexcept;

        // Interactive viewport brush sculpting, erosion, ramp grading & texture splat painting
        bool applyBrush(const Vec3& hitWorldPos, const LandscapeBrushSettings& brush, f32 dt);
        bool sculptRamp(const Vec3& startPos, const Vec3& endPos, f32 halfWidth, bool paintCobble = true);

        // Terrain Stroke Undo / Redo Stack
        void pushUndoSnapshot();
        bool undo();
        bool redo();
        [[nodiscard]] bool canUndo() const noexcept { return !m_undoStack.empty(); }
        [[nodiscard]] bool canRedo() const noexcept { return !m_redoStack.empty(); }

        // Binary .achterrain Persistence
        Result<void> saveToFile(const std::string& filePath) const;
        Result<void> loadFromFile(const std::string& filePath);

        // Build or rebuild GPU mesh from current heightfield & splat weights
        [[nodiscard]] std::unique_ptr<Mesh> buildMesh(const std::string& meshName = "CitadelLandscape") const;
        void rebuildAndUpload(AssetManager& assets, const std::string& meshName = "CitadelLandscape") const;

    private:
        struct Snapshot
        {
            std::vector<f32> heights;
            std::vector<Vec4> splats;
        };
        static constexpr usize kMaxTerrainUndo = 16;
        std::deque<Snapshot> m_undoStack;
        std::deque<Snapshot> m_redoStack;
    };
}
