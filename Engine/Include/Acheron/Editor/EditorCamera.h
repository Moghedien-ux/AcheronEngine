#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Renderer/SceneRenderer.h>

namespace acheron
{
    class EditorCamera final
    {
    public:
        EditorCamera();

        void update(const Input& input, f32 deltaTime, bool viewportHovered);
        void focusOn(const Vec3& target, f32 distance = 6.0f);
        void lookAt(const Vec3& eye, const Vec3& target) noexcept;
        void reset();

        [[nodiscard]] RenderCameraData buildCameraData(Extent2u viewport) const noexcept;
        [[nodiscard]] Ray screenPointToRay(const Vec2& clientPos, Extent2u viewport) const noexcept;

        [[nodiscard]] Vec3 position() const noexcept { return m_position; }
        [[nodiscard]] Vec3 forward() const noexcept;
        [[nodiscard]] Vec3 right() const noexcept;
        [[nodiscard]] Vec3 up() const noexcept;

        f32 moveSpeed{ 8.5f };
        f32 lookSensitivity{ 0.0028f };
        f32 fovDeg{ 60.0f };
        f32 nearZ{ 0.1f };
        f32 farZ{ 500.0f };

    private:
        Vec3 m_position{ 0.0f, 5.2f, -13.5f };
        Vec3 m_focusPoint{ 0.0f, 1.5f, 1.0f };
        f32 m_yaw{ 0.0f };
        f32 m_pitch{ -0.24f };
    };
}
