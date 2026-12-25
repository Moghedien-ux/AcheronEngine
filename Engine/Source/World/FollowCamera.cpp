#include <Acheron/World/FollowCamera.h>
#include <Acheron/Platform/InputMap.h>
#include "../Physics/World.h"
#include <algorithm>
#include <cmath>

namespace acheron::world
{
    void updateFollowCameras(Scene& scene, f32 dt, const platform::InputState* input)
    {
        if (dt <= 0.0f) return;
        scene.registry().each<FollowCameraComponent, TransformComponent>([&](EntityId e, FollowCameraComponent& c, TransformComponent& tr) {
            const EntityId parent = scene.parentOf(e);
            if (!parent || !scene.isValid(parent)) return;
            auto* camera = scene.registry().tryGet<CameraComponent>(e);
            const bool used = !camera || camera->priority > 0;
            DVec3 place{}; Quat turn{}; Vec3 scale{};
            physics::worldPlace(scene, parent, place, turn, scale);
            const Vec3 ahead = turn.rotate({ 0, 0, 1 });
            const f32 flat = std::sqrt(ahead.x * ahead.x + ahead.z * ahead.z);
            const f32 yaw = flat > 0.15f ? std::atan2(ahead.x, ahead.z) : c.yaw, pitch = c.followPitch ? std::asin(std::clamp(ahead.y, -1.0f, 1.0f)) : 0.0f;
            const DVec3 look = place + DVec3{ 0, c.height, 0 };
            if (!c.started || (look - c.seen).length() > 25.0)  // new, or its parent was put somewhere else
            {
                c.started = true;
                c.yaw = yaw; c.pitch = pitch; c.seen = c.at = look;
                c.lookYaw = c.lookPitch = 0.0f; c.away = c.distance; c.sinceLook = 1e3f;
                if (camera && c.fov <= 0.0f) c.fov = camera->fovDegrees;
            }
            const f32 speed = static_cast<f32>((look - c.seen).length()) / dt;
            c.seen = look;

            const platform::InputState* hand = input;
            if (input && input->players)  // T25.7: of the one who sits in it
                scene.registry().each<CharacterControllerComponent>([&](EntityId who, const CharacterControllerComponent& cc) { if (cc.seated && scene.isAncestor(parent, who)) hand = input->of(cc.player); });
            if (used && c.mouse && hand)
            {
                const Vec2 stick = hand->actions().value(*hand, "Look");
                const f32 x = hand->rawDeltaX * 0.0025f + stick.x * 2.6f * dt, y = hand->rawDeltaY * 0.0025f - stick.y * 1.8f * dt;
                c.sinceLook = std::abs(x) + std::abs(y) > 1e-4f ? 0.0f : c.sinceLook + dt;
                c.lookYaw   = std::remainder(c.lookYaw + x, kTwoPi);
                c.lookPitch = std::clamp(c.lookPitch + y, -0.9f, 1.1f);
                if (c.sinceLook > 1.5f && speed > 2.0f) { const f32 keep = std::exp(-2.5f * dt); c.lookYaw *= keep; c.lookPitch *= keep; }
            }
            const auto towards = [&](f32 seconds) { return seconds > 1e-3f ? 1.0f - std::exp(-dt * 2.0f / seconds) : 1.0f; };
            c.yaw   += std::remainder(yaw - c.yaw, kTwoPi) * towards(c.turnSeconds);
            c.pitch += (pitch - c.pitch) * towards(c.turnSeconds);
            c.at    += (look - c.at) * static_cast<f64>(towards(c.moveSeconds));
            const f32 quick = (std::min)(speed / 40.0f, 1.5f);
            const f32 a = c.yaw + c.lookYaw, b = std::clamp(c.pitch - c.pitchDegrees * kDegToRad - c.lookPitch, -1.45f, 1.45f);
            const Vec3 way{ std::cos(b) * std::sin(a), std::sin(b), std::cos(b) * std::cos(a) };
            f32 distance = c.distance * (1.0f + c.speedDistance * quick);
            if (c.collide && used)
            {
                physics::QueryFilter filter;
                filter.ignore = parent;
                filter.ignoreParts = true;
                filter.characters = false;
                physics::RayHit hit;
                if (physics::SimPhysics::raycast(scene, c.at.toFloat(), -way, distance + 0.3f, hit, filter)) distance = (std::max)(hit.distance - 0.3f, 0.3f);
            }
            c.away += (distance - c.away) * (distance < c.away ? 1.0f : 1.0f - std::exp(-4.0f * dt));  // in at once, out slowly
            const DVec3 eye = c.at - DVec3(way * c.away);
            const Quat inverse = turn.conjugate();
            const Vec3 local = inverse.rotate((eye - place).toFloat());
            const auto per = [](f32 v, f32 k) { return std::abs(k) > 1e-6f ? v / k : 0.0f; };
            tr.position = DVec3(Vec3{ per(local.x, scale.x), per(local.y, scale.y), per(local.z, scale.z) });
            tr.rotation = (inverse * Quat::fromAxisAngle({ 0, 1, 0 }, a) * Quat::fromAxisAngle({ 1, 0, 0 }, -b)).normalized();
            if (camera && c.fov > 0.0f) camera->fovDegrees = c.fov + c.speedFov * quick;
        });
    }
}
