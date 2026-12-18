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

        f32 rayToPlaneDistance(const Ray& ray, const Vec3& planeOrigin, const Vec3& planeNormal) noexcept
        {
            const f32 denom = Vec3::dot(planeNormal, ray.direction);
            if (std::abs(denom) < 1e-6f) return -1.0f;
            const f32 t = Vec3::dot(planeOrigin - ray.origin, planeNormal) / denom;
            return t >= 0.0f ? t : -1.0f;
        }

        void drawThickLine(DebugRenderer& debug, const Vec3& a, const Vec3& b, const Vec4& color, f32 thickness, bool overlay)
        {
            const Vec3 dir = (b - a).normalized();
            const Vec3 up = (std::abs(Vec3::dot(dir, Vec3::unitY())) > 0.9f) ? Vec3::unitZ() : Vec3::unitY();
            const Vec3 right = Vec3::cross(dir, up).normalized();
            const Vec3 up2 = Vec3::cross(right, dir).normalized();

            const int steps = (std::max)(2, (int)(thickness * 6.0f));
            for (int i = -steps; i <= steps; ++i)
            {
                const f32 off = static_cast<f32>(i) * thickness * 0.25f;
                debug.drawLine(a + right * off + up2 * off, b + right * off + up2 * off, color, overlay);
            }
        }
    }

    f32 TransformGizmo::computeScale(const Vec3& gizmoPos, const Vec3& cameraPos) const noexcept
    {
        const f32 dist = (gizmoPos - cameraPos).length();
        return std::clamp(dist * 0.18f, 0.5f, 12.0f);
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

        if (mode == GizmoMode::Translate)
        {
            const Vec3 toCam = ray.origin - origin;
            const f32 distToCenter = Vec3::cross(toCam, ray.direction).length();
            if (distToCenter < scale * 0.30f)
                return 99;
        }

        if (mode == GizmoMode::Rotate)
        {
            const f32 ringR = scale * 0.95f;
            const f32 tol   = scale * 0.18f;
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
            const f32 lineTol = scale * 0.16f;
            const f32 planeTol = scale * 0.35f;
            i32 best = -1;
            f32 bestDist = std::numeric_limits<f32>::max();

            for (int i = 0; i < 3; ++i)
            {
                const f32 dLine = rayToSegmentDistance(ray, origin + axes[i] * (scale * 0.10f), origin + axes[i] * scale);
                if (dLine < lineTol && dLine < bestDist)
                {
                    bestDist = dLine;
                    best = i;
                }

                const Vec3 planeNormal = Vec3::cross(axes[(i + 1) % 3], axes[(i + 2) % 3]);
                const f32 tPlane = rayToPlaneDistance(ray, origin, planeNormal);
                if (tPlane > 0.0f)
                {
                    const Vec3 hitPos = ray.at(tPlane);
                    const Vec3 hitRel = hitPos - origin;
                    const f32 projOnAxis = Vec3::dot(hitRel, axes[i]);
                    const Vec3 perpVec = hitRel - axes[i] * projOnAxis;
                    const f32 perpDist = perpVec.length();
                    const bool nearAxis = std::abs(projOnAxis) > scale * 0.15f && projOnAxis < scale * 1.05f;
                    if (perpDist < planeTol && nearAxis && perpDist < bestDist)
                    {
                        bestDist = perpDist;
                        best = i + 100;
                    }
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
                m_dragAxisDir    = axes[m_activeAxis % 100];
                m_dragOrigin     = transform.worldPosition;
                m_isPlaneDrag    = m_hoveredAxis >= 100;
                m_dragStartHitDir = Vec3::unitX();

                if (mode == GizmoMode::Rotate)
                {
                    f32 t = 0.0f;
                    if (mouseRay.intersectPlane(m_dragOrigin, m_dragAxisDir, t))
                    {
                        m_dragStartHitDir = (mouseRay.at(t) - m_dragOrigin).normalized();
                    }
                }
                else if (m_isPlaneDrag && mode == GizmoMode::Translate)
                {
                    const int i = m_hoveredAxis - 100;
                    const Vec3 planeNormal = Vec3::cross(axes[(i + 1) % 3], axes[(i + 2) % 3]);
                    m_dragPlaneNormal = planeNormal;
                    f32 t = 0.0f;
                    if (mouseRay.intersectPlane(m_dragOrigin, planeNormal, t))
                    {
                        m_dragStartHitDir = (mouseRay.at(t) - m_dragOrigin).normalized();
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
            m_isPlaneDrag = false;
            return true;
        }

        if (mode == GizmoMode::Translate)
        {
            if (m_isPlaneDrag)
            {
                f32 t = 0.0f;
                if (mouseRay.intersectPlane(m_dragOrigin, m_dragPlaneNormal, t))
                {
                    const Vec3 curHit = mouseRay.at(t);
                    const Vec3 delta = curHit - m_dragOrigin;
                    const Vec3 planeDelta = delta - m_dragPlaneNormal * Vec3::dot(delta, m_dragPlaneNormal);
                    transform.position = m_dragStartPos + planeDelta;
                    if (snapEnabled)
                    {
                        const f32 snap = 0.5f;
                        transform.position.x = std::round(transform.position.x / snap) * snap;
                        transform.position.y = std::round(transform.position.y / snap) * snap;
                        transform.position.z = std::round(transform.position.z / snap) * snap;
                    }
                }
            }
            else
            {
                const f32 curParam = projectRayOntoAxis(mouseRay, m_dragOrigin, m_dragAxisDir);
                f32 delta = curParam - m_dragStartParam;
                if (snapEnabled) delta = std::round(delta * 4.0f) * 0.25f;
                transform.position = m_dragStartPos + m_dragAxisDir * delta;
            }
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
            { 1.00f, 0.25f, 0.25f, 1.00f },
            { 0.22f, 0.95f, 0.35f, 1.00f },
            { 0.25f, 0.60f, 1.00f, 1.00f }
        };
        const Vec4 hiColor{ 1.0f, 0.95f, 0.30f, 1.0f };
        const Vec4 centerColor{ 1.0f, 1.0f, 1.0f, 1.0f };

        const bool active = m_dragging || m_hoveredAxis >= 0;

        for (int i = 0; i < 3; ++i)
        {
            const bool hovered = (!m_dragging && m_hoveredAxis == i) || (m_dragging && m_activeAxis == i);
            const bool planeHovered = m_dragging && m_isPlaneDrag && (m_activeAxis - 100) == i;
            const bool isActive = hovered || planeHovered;
            const Vec4 col = isActive ? hiColor : baseColors[i];

            if (mode == GizmoMode::Translate)
            {
                const Vec3 planeNormal = Vec3::cross(axes[(i + 1) % 3], axes[(i + 2) % 3]);
                const Vec4 pCol{ col.x, col.y, col.z, isActive ? 0.35f : 0.15f };
                debug.drawCircle(origin, planeNormal, gScale * 0.45f, pCol, 32, true);

                drawThickLine(debug, origin, origin + axes[i] * gScale, col, gScale * 0.10f, true);
                debug.drawArrow(origin, origin + axes[i] * gScale, col, gScale * 0.35f, true);

                const Vec3 tip = origin + axes[i] * gScale;
                const Vec3 tipRight = axes[(i + 1) % 3] * (gScale * 0.10f);
                const Vec3 tipUp    = axes[(i + 2) % 3] * (gScale * 0.10f);
                debug.drawLine(tip - tipRight, tip + tipRight, col, true);
                debug.drawLine(tip - tipUp,    tip + tipUp,    col, true);
            }
            else if (mode == GizmoMode::Scale)
            {
                drawThickLine(debug, origin, origin + axes[i] * gScale, col, gScale * 0.08f, true);
                const Vec3 tip = origin + axes[i] * gScale;
                debug.drawObb(tip, transform.worldRotation, Vec3(gScale * 0.14f), col, true);
            }
            else if (mode == GizmoMode::Rotate)
            {
                for (int ring = 0; ring < 3; ++ring)
                {
                    const f32 ringRad = gScale * (0.90f + ring * 0.025f);
                    debug.drawCircle(origin, axes[i], ringRad, col, 64, true);
                }
            }
        }

        if (mode == GizmoMode::Translate && active)
        {
            const bool centerHovered = m_hoveredAxis == 99 || (m_dragging && m_activeAxis == 99);
            const Vec4 cCol = centerHovered ? hiColor : centerColor;
            debug.drawSphere(origin, gScale * 0.18f, cCol, 24, true);
            const f32 ch = gScale * 0.14f;
            drawThickLine(debug, origin - axes[0] * ch, origin + axes[0] * ch, cCol, gScale * 0.06f, true);
            drawThickLine(debug, origin - axes[1] * ch, origin + axes[1] * ch, cCol, gScale * 0.06f, true);
            drawThickLine(debug, origin - axes[2] * ch, origin + axes[2] * ch, cCol, gScale * 0.06f, true);
        }
    }
}
