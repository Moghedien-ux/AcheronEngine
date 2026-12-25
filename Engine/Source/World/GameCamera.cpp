#include <Acheron/World/GameCamera.h>
#include <Acheron/World/Components.h>
#include <algorithm>
#include <cmath>

namespace acheron::world
{
    Vec3 CameraView::forward() const noexcept { return { std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw) }; }

    CameraView GameCamera::update(const Scene& scene, const CameraView& base, f32 dt, const CameraShot* shot, i32 player)
    {
        ecs::EntityId best = ecs::kNullEntity;
        const CameraComponent* camera = nullptr;
        scene.registry().each<CameraComponent>([&](ecs::EntityId e, const CameraComponent& c) {
            if (c.priority > 0 && (c.player == 0 || c.player == player) && (!camera || c.priority > camera->priority)) { best = e; camera = &c; }
        });
        CameraView wanted = base;
        if (camera)
        {
            const TransformComponent& tr = scene.registry().get<TransformComponent>(best);
            const Vec3 f = tr.world.transformVector({ 0, 0, 1 }).normalized();
            wanted = { tr.worldPosition, std::atan2(f.x, f.z), std::asin(std::clamp(f.y, -0.99f, 0.99f)), camera->fovDegrees };
            if (camera->flat)  // T25.7: from far behind through a long lens
            {
                const f32 seen = (std::max)(camera->flatHeight, 0.05f), away = seen * 0.5f / std::tan(2.5f * kDegToRad);
                wanted.fovDegrees = 5.0f;
                wanted.position -= DVec3(f * away);
                wanted.clear = away - seen;
            }
        }
        if (shot) wanted = shot->view;
        m_cut = false;
        const bool inShot = shot != nullptr;
        if (inShot != m_inShot || (!inShot && best != m_source))
        {
            // Back to the player in the time it took to get here.
            m_blend = (std::max)(shot ? shot->blend : (camera && !m_inShot ? camera->blendSeconds : m_back), 0.0f);
            if (shot) m_back = shot->back;
            else if (camera) m_back = camera->blendSeconds;
            if (!m_started) m_blend = 0.0f;
            m_left   = m_blend;
            m_from   = m_shown;
            m_source = best;
            m_inShot = inShot;
            m_cut    = m_blend <= 0.0f;
        }
        else if (shot && shot->number != m_shot) { m_left = 0.0f; m_cut = true; }
        if (shot) m_shot = shot->number;
        m_left = (std::max)(0.0f, m_left - dt);
        CameraView v = wanted;
        if (m_left > 0.0f)
        {
            const f32 x = 1.0f - m_left / m_blend, t = x * x * (3.0f - 2.0f * x);
            v.position   = m_from.position + (wanted.position - m_from.position) * static_cast<f64>(t);
            v.yaw        = m_from.yaw + std::remainder(wanted.yaw - m_from.yaw, kTwoPi) * t;
            v.pitch      = m_from.pitch + (wanted.pitch - m_from.pitch) * t;
            v.fovDegrees = m_from.fovDegrees + (wanted.fovDegrees - m_from.fovDegrees) * t;
            v.clear      = m_from.clear + (wanted.clear - m_from.clear) * t;
        }
        m_shown   = v;
        m_started = true;
        return v;
    }
}
