#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    struct DebugLineVertex
    {
        Vec3 position;
        Vec4 color;
    };

    class DebugRenderer final
    {
    public:
        void clear();

        void drawLine(const Vec3& a, const Vec3& b, const Vec4& color, bool overlay = false);
        void drawRay(const Vec3& origin, const Vec3& dir, f32 length, const Vec4& color, bool overlay = false);
        void drawAabb(const AABB& box, const Vec4& color, bool overlay = false);
        void drawObb(const Vec3& center, const Quat& rot, const Vec3& halfExtents, const Vec4& color, bool overlay = false);
        void drawCircle(const Vec3& center, const Vec3& normal, f32 radius, const Vec4& color, u32 segments = 32, bool overlay = false);
        void drawSphere(const Vec3& center, f32 radius, const Vec4& color, u32 segments = 24, bool overlay = false);
        void drawCapsule(const Vec3& center, const Quat& rot, f32 radius, f32 height, const Vec4& color, bool overlay = false);
        void drawGrid(f32 halfExtent = 20.0f, f32 spacing = 1.0f, f32 y = 0.002f);
        void drawAxisTriad(const Vec3& origin, const Quat& rot, f32 length = 1.0f, bool overlay = true);
        void drawArrow(const Vec3& start, const Vec3& end, const Vec4& color, f32 headSize = 0.14f, bool overlay = true);

        [[nodiscard]] const std::vector<DebugLineVertex>& depthTestedVertices() const noexcept { return m_depthLines; }
        [[nodiscard]] const std::vector<DebugLineVertex>& overlayVertices() const noexcept { return m_overlayLines; }

    private:
        std::vector<DebugLineVertex> m_depthLines;
        std::vector<DebugLineVertex> m_overlayLines;
    };
}
