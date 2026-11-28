#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    class Scene;
    class DebugRenderer;

    // Auto-baked 2.5D Navigation Grid with fast A* Pathfinding over sculpted terrain & static obstacles
    class NavGrid final
    {
    public:
        u32 cellsX{ 64 };
        u32 cellsZ{ 64 };
        f32 cellSize{ 1.4f };
        Vec2 originXZ{ -44.8f, -44.8f };
        f32 maxWalkableSlopeDeg{ 38.0f };
        bool baked{ false };
        bool showDebugOverlay{ false };

        std::vector<u8> walkable; // 1 = walkable, 0 = blocked (steep cliff, water, or static collider)
        std::vector<f32> cellY;

        void bake(const Scene& scene);
        [[nodiscard]] std::vector<Vec3> findPath(const Vec3& startWorld, const Vec3& goalWorld) const;
        void drawDebug(DebugRenderer& debug) const;

        [[nodiscard]] bool isCellWalkable(i32 cx, i32 cz) const noexcept;
        [[nodiscard]] Vec3 cellCenter(i32 cx, i32 cz) const noexcept;
    };
}
