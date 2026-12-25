#include <Acheron/Editor/Gizmo.h>
#include <algorithm>
#include <cmath>

namespace acheron
{
    namespace
    {
        f32 rayToSegmentDistance(const Ray& ray, const Vec3& p0, const Vec3& p1) noexcept
        {
            const Vec3 u = ray.direction;
            const Vec3 v = p1 - p0;
            const Vec3 w = ray.origin - p0;
            const f32 a = Vec3::dot(u, u);
            const f32 b = Vec3::dot(u, v);
            const f32 c = Vec3::dot(v, v);
            const f32 d = Vec3::dot(u, w);
            const f32 e = Vec3::dot(v, w);
            const f32 denom = a * c - b * b;

            f32 sc = 0.0f, tc = 0.0f;
            if (denom < 1e-6f)
            {
                tc = (c > 1e-6f) ? std::clamp(e / c, 0.0f, 1.0f) : 0.0f;
                sc = (std::max)(0.0f, (b * tc - d) / (std::max)(a, 1e-6f));
            }
            else
            {
                sc = (std::max)(0.0f, (b * e - c * d) / denom);
                tc = std::clamp((a * e - b * d) / denom, 0.0f, 1.0f);
                sc = (std::max)(0.0f, (b * tc - d) / (std::max)(a, 1e-6f));
            }

            const Vec3 dp = (ray.origin + u * sc) - (p0 + v * tc);
            return dp.length();
        }
    }

    f32 TransformGizmo::computeScale(const Vec3& gizmoPos, const Vec3& cameraPos) const noexcept
    {
        const f32 dist = (gizmoPos - cameraPos).length();
        return std::clamp(dist * 0.16f, 0.35f, 8.0f);
    }

    void TransformGizmo::getAxes(const ecs::TransformComponent& tr, Vec3 outAxes[3]) const noexcept
    {
        if (space == GizmoSpace::Local || mode == GizmoMode::Scale)
        {
            outAxes[0] = tr.worldRotation.rotate(Vec3::unitX()).normalized();
            outAxes[1] = tr.worldRotation.rotate(Vec3::unitY()).normalized();
            outAxes[2] = tr.worldRotation.rotate(Vec3::unitZ()).normalized();
        }
        else
        {
            outAxes[0] = Vec3::unitX();
            outAxes[1] = Vec3::unitY();
            outAxes[2] = Vec3::unitZ();
        }
    }

    f32 TransformGizmo::projectRayOntoAxis(const Ray& ray, const Vec3& axisOrigin, const Vec3& axisDir) const noexcept
    {
        const Vec3 w0 = ray.origin - axisOrigin;
        const f32 a = Vec3::dot(ray.direction, ray.direction);
        const f32 b = Vec3::dot(ray.direction, axisDir);
        const f32 c = Vec3::dot(axisDir, axisDir);
        const f32 d = Vec3::dot(ray.direction, w0);
        const f32 e = Vec3::dot(axisDir, w0);
        const f32 denom = a * c - b * b;
        if (std::abs(denom) < 1e-6f) return 0.0f;
        return (a * e - b * d) / denom;
    }

    i32 TransformGizmo::hitTestAxis(const ecs::TransformComponent& tr, const Ray& ray, f32 scale) const noexcept
    {
        Vec3 axes[3];
        getAxes(tr, axes);
        const Vec3 origin = tr.worldPosition;

        if (mode == GizmoMode::Rotate)
        {
            const f32 ringR = scale * 0.95f;
            const f32 tol   = scale * 0.14f;
            i32 best = -1;
            f32 bestErr = tol;
            for (int i = 0; i < 3; ++i)
            {
                f32 t = 0.0f;
                if (ray.intersectPlane(origin, axes[i], t))
                {
                    const f32 r = (ray.at(t) - origin).length();
                    const f32 err = std::abs(r - ringR);
                    if (err < bestErr)
                    {
                        bestErr = err;
                        best = i;
                    }
                }
            }
            return best;
        }
        else
        {
            const f32 tol = scale * 0.13f;
            i32 best = -1;
            f32 bestDist = tol;
            for (int i = 0; i < 3; ++i)
            {
                const f32 d = rayToSegmentDistance(ray, origin + axes[i] * (scale * 0.12f), origin + axes[i] * scale);
                if (d < bestDist)
                {
                    bestDist = d;
                    best = i;
                }
            }
            return best;
        }
    }

    bool TransformGizmo::update(
        ecs::TransformComponent& transform,
        const Ray& mouseRay,
        const Vec3& cameraPos,
        bool mouseDown,
        bool mousePressed,
        bool mouseReleased,
        bool snapEnabled)
    {
        m_justFinished = false;
        if (!enabled)
        {
            m_dragging = false;
            m_hoveredAxis = -1;
            return false;
        }

        const f32 gScale = computeScale(transform.worldPosition, cameraPos);

        if (!m_dragging)
        {
            m_hoveredAxis = hitTestAxis(transform, mouseRay, gScale);
            if (mousePressed && m_hoveredAxis >= 0)
            {
                Vec3 axes[3];
                getAxes(transform, axes);
                m_activeAxis     = m_hoveredAxis;
                m_dragging       = true;
                m_dragStartPos   = transform.position;
                m_dragStartRot   = transform.rotation;
                m_dragStartScale = transform.scale;
                m_dragAxisDir    = axes[m_activeAxis];
                m_dragOrigin     = transform.worldPosition;

                if (mode == GizmoMode::Rotate)
                {
                    f32 t = 0.0f;
                    if (mouseRay.intersectPlane(m_dragOrigin, m_dragAxisDir, t))
                    {
                        m_dragStartHitDir = (mouseRay.at(t) - m_dragOrigin).normalized();
                    }
                    else
                    {
                        m_dragStartHitDir = Vec3::unitX();
                    }
                }
                else
                {
                    m_dragStartParam = projectRayOntoAxis(mouseRay, m_dragOrigin, m_dragAxisDir);
                }
                return true;
            }
            return false;
        }

        if (mouseReleased || !mouseDown)
        {
            m_dragging = false;
            m_activeAxis = -1;
            m_justFinished = true;
            return true;
        }

        if (mode == GizmoMode::Translate)
        {
            const f32 curParam = projectRayOntoAxis(mouseRay, m_dragOrigin, m_dragAxisDir);
            f32 delta = curParam - m_dragStartParam;
            if (snapEnabled) delta = std::round(delta * 4.0f) * 0.25f;
            transform.position = m_dragStartPos + m_dragAxisDir * delta;
        }
        else if (mode == GizmoMode::Scale)
        {
            const f32 curParam = projectRayOntoAxis(mouseRay, m_dragOrigin, m_dragAxisDir);
            f32 delta = (curParam - m_dragStartParam) / (std::max)(gScale, 0.2f);
            if (snapEnabled) delta = std::round(delta * 4.0f) * 0.25f;
            Vec3 newScale = m_dragStartScale;
            newScale[m_activeAxis] = (std::max)(0.05f, m_dragStartScale[m_activeAxis] * (1.0f + delta));
            transform.scale = newScale;
        }
        else if (mode == GizmoMode::Rotate)
        {
            f32 t = 0.0f;
            if (mouseRay.intersectPlane(m_dragOrigin, m_dragAxisDir, t))
            {
                const Vec3 curDir = (mouseRay.at(t) - m_dragOrigin).normalized();
                const f32 cosA = std::clamp(Vec3::dot(m_dragStartHitDir, curDir), -1.0f, 1.0f);
                const f32 sinA = Vec3::dot(Vec3::cross(m_dragStartHitDir, curDir), m_dragAxisDir);
                f32 angle = std::atan2(sinA, cosA);
                if (snapEnabled)
                {
                    constexpr f32 snapRad = 15.0f * kDegToRad;
                    angle = std::round(angle / snapRad) * snapRad;
                }
                const Quat dq = Quat::fromAxisAngle(m_dragAxisDir, angle);
                transform.rotation = (dq * m_dragStartRot).normalized();
            }
        }

        return true;
    }

    void TransformGizmo::draw(DebugRenderer& debug, const ecs::TransformComponent& transform, const Vec3& cameraPos) const
    {
        if (!enabled) return;

        Vec3 axes[3];
        getAxes(transform, axes);
        const Vec3 origin = transform.worldPosition;
        const f32 gScale  = computeScale(origin, cameraPos);

        const Vec4 baseColors[3] = {
            { 0.96f, 0.24f, 0.24f, 1.0f },
            { 0.22f, 0.92f, 0.34f, 1.0f },
            { 0.25f, 0.56f, 1.00f, 1.0f }
        };
        const Vec4 hiColor{ 1.0f, 0.92f, 0.25f, 1.0f };

        for (int i = 0; i < 3; ++i)
        {
            const bool active = (m_dragging && m_activeAxis == i) || (!m_dragging && m_hoveredAxis == i);
            const Vec4 col = active ? hiColor : baseColors[i];

            if (mode == GizmoMode::Translate)
            {
                debug.drawArrow(origin, origin + axes[i] * gScale, col, gScale * 0.18f, true);
            }
            else if (mode == GizmoMode::Scale)
            {
                const Vec3 tip = origin + axes[i] * gScale;
                debug.drawLine(origin, tip, col, true);
                debug.drawObb(tip, transform.worldRotation, Vec3(gScale * 0.065f), col, true);
            }
            else if (mode == GizmoMode::Rotate)
            {
                debug.drawCircle(origin, axes[i], gScale * 0.95f, col, 48, true);
            }
        }
    }
}
