#include <Acheron/Renderer/DebugRenderer.h>
#include <cmath>

namespace acheron
{
    void DebugRenderer::clear()
    {
        m_depthLines.clear();
        m_overlayLines.clear();
    }

    void DebugRenderer::drawLine(const Vec3& a, const Vec3& b, const Vec4& color, bool overlay)
    {
        auto& dst = overlay ? m_overlayLines : m_depthLines;
        dst.push_back({ a, color });
        dst.push_back({ b, color });
    }

    void DebugRenderer::drawRay(const Vec3& origin, const Vec3& dir, f32 length, const Vec4& color, bool overlay)
    {
        drawLine(origin, origin + dir.normalized() * length, color, overlay);
    }

    void DebugRenderer::drawAabb(const AABB& box, const Vec4& color, bool overlay)
    {
        if (!box.isValid()) return;
        const Vec3& mn = box.min;
        const Vec3& mx = box.max;
        const Vec3 c[8] = {
            { mn.x, mn.y, mn.z }, { mx.x, mn.y, mn.z },
            { mx.x, mx.y, mn.z }, { mn.x, mx.y, mn.z },
            { mn.x, mn.y, mx.z }, { mx.x, mn.y, mx.z },
            { mx.x, mx.y, mx.z }, { mn.x, mx.y, mx.z }
        };
        const int edges[12][2] = {
            {0,1},{1,2},{2,3},{3,0},
            {4,5},{5,6},{6,7},{7,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : edges) drawLine(c[e[0]], c[e[1]], color, overlay);
    }

    void DebugRenderer::drawObb(const Vec3& center, const Quat& rot, const Vec3& halfExtents, const Vec4& color, bool overlay)
    {
        const Vec3 ax = rot.rotate(Vec3::unitX()) * halfExtents.x;
        const Vec3 ay = rot.rotate(Vec3::unitY()) * halfExtents.y;
        const Vec3 az = rot.rotate(Vec3::unitZ()) * halfExtents.z;

        const Vec3 c[8] = {
            center - ax - ay - az, center + ax - ay - az,
            center + ax + ay - az, center - ax + ay - az,
            center - ax - ay + az, center + ax - ay + az,
            center + ax + ay + az, center - ax + ay + az
        };
        const int edges[12][2] = {
            {0,1},{1,2},{2,3},{3,0},
            {4,5},{5,6},{6,7},{7,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : edges) drawLine(c[e[0]], c[e[1]], color, overlay);
    }

    void DebugRenderer::drawCircle(const Vec3& center, const Vec3& normal, f32 radius, const Vec4& color, u32 segments, bool overlay)
    {
        const Vec3 n = normal.normalized();
        const Vec3 ref = (std::abs(n.y) < 0.99f) ? Vec3::unitY() : Vec3::unitX();
        const Vec3 u = Vec3::cross(ref, n).normalized() * radius;
        const Vec3 v = Vec3::cross(n, u).normalized() * radius;

        Vec3 prev = center + u;
        for (u32 i = 1; i <= segments; ++i)
        {
            const f32 ang = static_cast<f32>(i) * (kTwoPi / static_cast<f32>(segments));
            const Vec3 cur = center + u * std::cos(ang) + v * std::sin(ang);
            drawLine(prev, cur, color, overlay);
            prev = cur;
        }
    }

    void DebugRenderer::drawSphere(const Vec3& center, f32 radius, const Vec4& color, u32 segments, bool overlay)
    {
        drawCircle(center, Vec3::unitX(), radius, color, segments, overlay);
        drawCircle(center, Vec3::unitY(), radius, color, segments, overlay);
        drawCircle(center, Vec3::unitZ(), radius, color, segments, overlay);
    }

    void DebugRenderer::drawCapsule(const Vec3& center, const Quat& rot, f32 radius, f32 height, const Vec4& color, bool overlay)
    {
        const Vec3 ax = rot.rotate(Vec3::unitX()).normalized();
        const Vec3 ay = rot.rotate(Vec3::unitY()).normalized();
        const Vec3 az = rot.rotate(Vec3::unitZ()).normalized();
        const f32 hh = height * 0.5f;
        const Vec3 top = center + ay * hh;
        const Vec3 bot = center - ay * hh;

        drawCircle(top, ay, radius, color, 20, overlay);
        drawCircle(bot, ay, radius, color, 20, overlay);
        drawLine(top + ax * radius, bot + ax * radius, color, overlay);
        drawLine(top - ax * radius, bot - ax * radius, color, overlay);
        drawLine(top + az * radius, bot + az * radius, color, overlay);
        drawLine(top - az * radius, bot - az * radius, color, overlay);
        drawSphere(top, radius, color, 16, overlay);
        drawSphere(bot, radius, color, 16, overlay);
    }

    void DebugRenderer::drawGrid(f32 halfExtent, f32 spacing, f32 y)
    {
        const int count = static_cast<int>(halfExtent / spacing);
        const Vec4 minorCol{ 0.30f, 0.34f, 0.40f, 0.45f };
        const Vec4 majorCol{ 0.44f, 0.49f, 0.58f, 0.72f };
        const Vec4 xAxisCol{ 0.88f, 0.24f, 0.24f, 0.90f };
        const Vec4 zAxisCol{ 0.24f, 0.50f, 0.94f, 0.90f };

        for (int i = -count; i <= count; ++i)
        {
            const f32 p = static_cast<f32>(i) * spacing;
            const bool major = (i % 5) == 0;

            const Vec4 colX = (i == 0) ? xAxisCol : (major ? majorCol : minorCol);
            const Vec4 colZ = (i == 0) ? zAxisCol : (major ? majorCol : minorCol);

            drawLine({ -halfExtent, y, p }, { halfExtent, y, p }, colX, false);
            drawLine({ p, y, -halfExtent }, { p, y, halfExtent }, colZ, false);
        }
    }

    void DebugRenderer::drawAxisTriad(const Vec3& origin, const Quat& rot, f32 length, bool overlay)
    {
        drawArrow(origin, origin + rot.rotate(Vec3::unitX()) * length, { 0.95f, 0.22f, 0.22f, 1.0f }, length * 0.16f, overlay);
        drawArrow(origin, origin + rot.rotate(Vec3::unitY()) * length, { 0.22f, 0.92f, 0.32f, 1.0f }, length * 0.16f, overlay);
        drawArrow(origin, origin + rot.rotate(Vec3::unitZ()) * length, { 0.24f, 0.54f, 0.98f, 1.0f }, length * 0.16f, overlay);
    }

    void DebugRenderer::drawArrow(const Vec3& start, const Vec3& end, const Vec4& color, f32 headSize, bool overlay)
    {
        drawLine(start, end, color, overlay);
        const Vec3 dir = (end - start).normalized();
        if (dir.lengthSq() < 1e-6f) return;
        const Vec3 ref = (std::abs(dir.y) < 0.99f) ? Vec3::unitY() : Vec3::unitX();
        const Vec3 side1 = Vec3::cross(ref, dir).normalized();
        const Vec3 side2 = Vec3::cross(dir, side1).normalized();
        const Vec3 base = end - dir * headSize;
        const f32 r = headSize * 0.36f;

        drawLine(end, base + side1 * r, color, overlay);
        drawLine(end, base - side1 * r, color, overlay);
        drawLine(end, base + side2 * r, color, overlay);
        drawLine(end, base - side2 * r, color, overlay);
    }
}
