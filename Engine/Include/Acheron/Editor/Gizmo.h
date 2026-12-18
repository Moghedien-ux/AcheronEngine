#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Renderer/DebugRenderer.h>

namespace acheron
{
    enum class GizmoMode : u8
    {
        Translate = 0,
        Rotate    = 1,
        Scale     = 2
    };

    enum class GizmoSpace : u8
    {
        World = 0,
        Local = 1
    };

    class TransformGizmo final
    {
    public:
        GizmoMode mode{ GizmoMode::Translate };
        GizmoSpace space{ GizmoSpace::World };
        bool enabled{ true };
        bool snapToGrid{ false };

        // Update hover & drag interaction; returns true if the gizmo consumed mouse input this frame
        bool update(
            ecs::TransformComponent& transform,
            const Ray& mouseRay,
            const Vec3& cameraPos,
            bool mouseDown,
            bool mousePressed,
            bool mouseReleased,
            bool snapEnabled);

        void draw(DebugRenderer& debug, const ecs::TransformComponent& transform, const Vec3& cameraPos) const;

        [[nodiscard]] bool isDragging() const noexcept { return m_dragging; }
        [[nodiscard]] bool isHovered() const noexcept { return m_hoveredAxis >= 0; }
        [[nodiscard]] bool justFinishedDrag() const noexcept { return m_justFinished; }

    private:
        [[nodiscard]] f32 computeScale(const Vec3& gizmoPos, const Vec3& cameraPos) const noexcept;
        void getAxes(const ecs::TransformComponent& tr, Vec3 outAxes[3]) const noexcept;
        [[nodiscard]] i32 hitTestAxis(const ecs::TransformComponent& tr, const Ray& ray, f32 scale) const noexcept;
        [[nodiscard]] f32 projectRayOntoAxis(const Ray& ray, const Vec3& axisOrigin, const Vec3& axisDir) const noexcept;

        i32 m_hoveredAxis{ -1 };
        i32 m_activeAxis{ -1 };
        bool m_dragging{ false };
        bool m_justFinished{ false };
        bool m_isPlaneDrag{ false };

        Vec3 m_dragStartPos{};
        Quat m_dragStartRot{};
        Vec3 m_dragStartScale{};
        f32  m_dragStartParam{ 0.0f };
        Vec3 m_dragStartHitDir{ Vec3::unitX() };
        Vec3 m_dragAxisDir{};
        Vec3 m_dragOrigin{};
        Vec3 m_dragPlaneNormal{ Vec3::unitY() };
    };
}
