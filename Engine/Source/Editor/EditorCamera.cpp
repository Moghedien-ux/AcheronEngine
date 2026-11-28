#include <Acheron/Editor/EditorCamera.h>
#include <algorithm>
#include <cmath>

namespace acheron
{
    EditorCamera::EditorCamera()
    {
        reset();
    }

    void EditorCamera::lookAt(const Vec3& eye, const Vec3& target) noexcept
    {
        m_position   = eye;
        m_focusPoint = target;
        const Vec3 dir = (m_focusPoint - m_position).normalized();
        m_yaw   = std::atan2(dir.x, dir.z);
        m_pitch = std::asin(std::clamp(dir.y, -0.99f, 0.99f));
    }

    void EditorCamera::reset()
    {
        lookAt({ -1.6f, 3.6f, -12.6f }, { 0.4f, 1.9f, 3.5f });
    }

    Vec3 EditorCamera::forward() const noexcept
    {
        const f32 cp = std::cos(m_pitch);
        return Vec3{ std::sin(m_yaw) * cp, std::sin(m_pitch), std::cos(m_yaw) * cp }.normalized();
    }

    Vec3 EditorCamera::right() const noexcept
    {
        return Vec3::cross(Vec3::unitY(), forward()).normalized();
    }

    Vec3 EditorCamera::up() const noexcept
    {
        return Vec3::cross(forward(), right()).normalized();
    }

    void EditorCamera::focusOn(const Vec3& target, f32 distance)
    {
        m_focusPoint = target;
        m_position = target - forward() * (std::max)(1.5f, distance);
    }

    void EditorCamera::update(const Input& input, f32 deltaTime, bool viewportHovered)
    {
        if (!viewportHovered) return;

        const f32 scroll = input.scrollDelta();
        const bool rmb = input.isMouseDown(MouseButton::Right);
        const bool mmb = input.isMouseDown(MouseButton::Middle);
        const bool alt = input.isKeyDown(VK_MENU);

        // Mouse wheel: adjust fly speed while RMB held, otherwise zoom along forward vector
        if (std::abs(scroll) > 1e-4f)
        {
            if (rmb)
            {
                moveSpeed = std::clamp(moveSpeed * (scroll > 0 ? 1.18f : 0.85f), 1.0f, 60.0f);
            }
            else
            {
                m_position += forward() * (scroll * 1.4f);
            }
        }

        // Right-Mouse FlyCam (RMB + Mouse Look + WASD/QE + Shift boost)
        if (rmb)
        {
            const Vec2 delta = input.mouseDelta();
            m_yaw   += delta.x * lookSensitivity;
            m_pitch -= delta.y * lookSensitivity;
            m_pitch = std::clamp(m_pitch, -1.52f, 1.52f);

            const f32 boost = input.isKeyDown(VK_SHIFT) ? 2.8f : (input.isKeyDown(VK_CONTROL) ? 0.35f : 1.0f);
            const f32 step = moveSpeed * boost * deltaTime;
            const Vec3 fwd = forward();
            const Vec3 rgt = right();

            if (input.isKeyDown('W')) m_position += fwd * step;
            if (input.isKeyDown('S')) m_position -= fwd * step;
            if (input.isKeyDown('D')) m_position += rgt * step;
            if (input.isKeyDown('A')) m_position -= rgt * step;
            if (input.isKeyDown('E') || input.isKeyDown(VK_SPACE)) m_position.y += step;
            if (input.isKeyDown('Q')) m_position.y -= step;

            m_focusPoint = m_position + fwd * 8.0f;
        }
        // Alt + LMB Orbit around focus point
        else if (alt && input.isMouseDown(MouseButton::Left))
        {
            const f32 radius = (std::max)(1.0f, (m_position - m_focusPoint).length());
            const Vec2 delta = input.mouseDelta();
            m_yaw   += delta.x * lookSensitivity * 1.3f;
            m_pitch -= delta.y * lookSensitivity * 1.3f;
            m_pitch = std::clamp(m_pitch, -1.50f, 1.50f);
            m_position = m_focusPoint - forward() * radius;
        }
        // Middle-Mouse Pan
        else if (mmb)
        {
            const Vec2 delta = input.mouseDelta();
            const f32 panScale = 0.015f * (std::max)(2.0f, (m_position - m_focusPoint).length() * 0.15f);
            const Vec3 shift = -right() * (delta.x * panScale) + up() * (delta.y * panScale);
            m_position   += shift;
            m_focusPoint += shift;
        }
    }

    RenderCameraData EditorCamera::buildCameraData(Extent2u viewport) const noexcept
    {
        RenderCameraData data;
        data.position = m_position;
        data.forward  = forward();
        data.view     = Mat4::lookAtLH(m_position, m_position + data.forward, Vec3::unitY());
        data.proj     = Mat4::perspectiveLH(fovDeg * kDegToRad, viewport.aspect(), nearZ, farZ);
        return data;
    }

    Ray EditorCamera::screenPointToRay(const Vec2& clientPos, Extent2u viewport) const noexcept
    {
        if (viewport.width == 0 || viewport.height == 0)
        {
            return { m_position, forward() };
        }
        const f32 ndcX = (2.0f * clientPos.x / static_cast<f32>(viewport.width)) - 1.0f;
        const f32 ndcY = 1.0f - (2.0f * clientPos.y / static_cast<f32>(viewport.height));

        const auto cam = buildCameraData(viewport);
        const Mat4 invVP = (cam.view * cam.proj).inverse();
        const Vec3 pNear = invVP.transformPoint({ ndcX, ndcY, 0.0f });
        const Vec3 pFar  = invVP.transformPoint({ ndcX, ndcY, 1.0f });

        return { pNear, (pFar - pNear).normalized() };
    }
}
