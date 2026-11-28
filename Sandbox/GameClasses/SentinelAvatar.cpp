#include "SentinelAvatar.h"
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Renderer/DebugRenderer.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <cmath>

namespace game
{
    ACH_REGISTER_CLASS(SentinelAvatar,    Avatar, Avatar)
    ACH_REGISTER_CLASS(RelicPickupVessel, Vessel, Vessel)
    ACH_REGISTER_CLASS(TurretVessel,      Vessel, Vessel)

    // =========================================================================
    // SentinelAvatar
    // =========================================================================
    void SentinelAvatar::onSpawn(acheron::GameplayContext& ctx)
    {
        acheron::Avatar::onSpawn(ctx);
        m_jumpsRemaining = allowDoubleJump ? 2 : 1;
        m_dashTimer  = 0.0f;
        m_dashActive = 0.0f;
    }

    void SentinelAvatar::onTick(acheron::GameplayContext& ctx, acheron::f32 dt)
    {
        using namespace acheron;
        const bool wasGrounded = m_grounded;
        Avatar::onTick(ctx, dt);
        if (m_grounded && !wasGrounded)
        {
            m_jumpsRemaining = allowDoubleJump ? 2 : 1;
        }

        if (auto* mr = getMeshRenderer(ctx))
        {
            mr->colorTint = Vec4(accentColor, 1.0f);
        }

        m_dashTimer = (std::max)(0.0f, m_dashTimer - dt);

        if (ctx.input && !ctx.inputCapturedByUi)
        {
            // E key: Kinetic forward air-dash with Ember shockwave VFX!
            if (ctx.input->isKeyPressed('E') && m_dashTimer <= 0.0f)
            {
                m_dashTimer  = dashCooldown;
                m_dashActive = 0.20f;
                m_dashDir    = Vec3{ std::sin(m_facingYaw), 0.0f, std::cos(m_facingYaw) }.normalized();
                if (ctx.audio) ctx.audio->playEffect(SoundEffect::ProjectileFire, 0.5f, 1.4f);
                if (const auto* tr = getTransform(ctx); tr && ctx.scene)
                {
                    EmberVFXSystem::triggerWorldBurst(*ctx.scene, tr->worldPosition + Vec3{ 0, 1.0f, 0 }, EmberPreset::DashShockwave, 36);
                }
            }

            // F key: Melee Greatsword Slash Combo + Kinetic Shockwave Impulse!
            if (ctx.input->isKeyPressed('F'))
            {
                if (auto* anim = ctx.scene->registry().tryGet<ecs::AnimatorComponent>(m_entity))
                {
                    anim->stateMachine.attackTimer = 0.56f;
                    anim->playClip("Attack", 0.06f);
                }
                if (ctx.audio) ctx.audio->playEffect(SoundEffect::ProjectileFire, 0.45f, 0.9f);
                if (const auto* tr = getTransform(ctx); tr && ctx.scene)
                {
                    const Vec3 fwd{ std::sin(m_facingYaw), 0.0f, std::cos(m_facingYaw) };
                    const Vec3 slashPos = tr->worldPosition + Vec3{ 0, 1.15f, 0 } + fwd * 1.45f;
                    EmberVFXSystem::triggerWorldBurst(*ctx.scene, slashPos, EmberPreset::ArcaneSparks, 28);

                    // Apply kinetic slash impulse to nearby dynamic rigid bodies
                    ctx.scene->registry().each<ecs::TransformComponent, ecs::RigidBodyComponent>(
                        [&](ecs::EntityId other, const auto& otr, auto& rb) {
                            if (other == m_entity || rb.type != ecs::BodyType::Dynamic) return;
                            const Vec3 diff = otr.worldPosition - slashPos;
                            if (diff.length() < 3.4f)
                            {
                                rb.applyImpulse((fwd + Vec3{ 0, 0.55f, 0 }).normalized() * 11.5f * rb.mass);
                            }
                        });
                }
            }

            // H key: Celebratory EmoteWave animation!
            if (ctx.input->isKeyPressed('H') && m_grounded)
            {
                if (auto* anim = ctx.scene->registry().tryGet<ecs::AnimatorComponent>(m_entity))
                {
                    anim->stateMachine.emoteTimer = 1.6f;
                    anim->playClip("EmoteWave", 0.16f);
                }
            }
        }

        if (auto* anim = ctx.scene->registry().tryGet<ecs::AnimatorComponent>(m_entity))
        {
            anim->stateMachine.isDashing = (m_dashActive > 0.0f);
        }

        if (m_dashActive > 0.0f)
        {
            m_dashActive = (std::max)(0.0f, m_dashActive - dt);
            if (auto* tr = getTransform(ctx))
            {
                tr->position += m_dashDir * (dashSpeed * dt);
            }
        }
    }

    // =========================================================================
    // RelicPickupVessel
    // =========================================================================
    void RelicPickupVessel::onSpawn(acheron::GameplayContext& ctx)
    {
        if (const auto* tr = getTransform(ctx)) m_baseY = tr->position.y;
        m_collected = false;
    }

    void RelicPickupVessel::onTick(acheron::GameplayContext& ctx, acheron::f32 dt)
    {
        using namespace acheron;
        if (m_collected || !ctx.scene) return;
        auto* tr = getTransform(ctx);
        if (!tr) return;

        tr->position.y = m_baseY + std::sin(ctx.elapsedTime * 2.6f + static_cast<f32>(m_entity.index)) * bobAmplitude;
        tr->rotation = (Quat::fromAxisAngle(Vec3::unitY(), spinSpeed * dt) * tr->rotation).normalized();

        // Check proximity to any Avatar in the scene
        auto& reg = ctx.scene->registry();
        reg.each<ecs::TransformComponent, ecs::VesselComponent>([&](ecs::EntityId e, const auto& otherTr, const auto& vc) {
            if (m_collected || e == m_entity || !vc.instance) return;
            if (vc.instance->classCategory() != ClassCategory::Avatar) return;

            const Vec3 avatarCenter = otherTr.worldPosition + Vec3{ 0.0f, 1.0f, 0.0f };
            if ((avatarCenter - tr->worldPosition).length() <= pickupRadius)
            {
                m_collected = true;
                if (auto* tag = reg.tryGet<ecs::TagComponent>(m_entity)) tag->active = false;
                if (ctx.addScore) ctx.addScore(pointValue);
                if (ctx.postBanner) ctx.postBanner(std::format("+{} Relic Collected!", pointValue));
                if (ctx.audio) ctx.audio->playEffect(SoundEffect::JumpImpulse, 0.65f, 1.5f);
                EmberVFXSystem::triggerWorldBurst(*ctx.scene, tr->worldPosition, EmberPreset::ArcaneSparks, 45);
            }
        });
    }

    // =========================================================================
    // TurretVessel
    // =========================================================================
    void TurretVessel::onTick(acheron::GameplayContext& ctx, acheron::f32 dt)
    {
        using namespace acheron;
        if (!ctx.scene) return;
        auto* tr = getTransform(ctx);
        if (!tr) return;

        Vec3 targetPos{};
        bool found = false;
        f32 bestDist = detectionRange;

        ctx.scene->registry().each<ecs::TransformComponent, ecs::VesselComponent>(
            [&](ecs::EntityId e, const auto& otherTr, const auto& vc) {
                if (e == m_entity || !vc.instance || vc.instance->classCategory() != ClassCategory::Avatar) return;
                const Vec3 p = otherTr.worldPosition + Vec3{ 0.0f, 1.25f, 0.0f };
                const f32 d = (p - tr->worldPosition).length();
                if (d < bestDist)
                {
                    bestDist  = d;
                    targetPos = p;
                    found     = true;
                }
            });

        if (found)
        {
            const Vec3 dir = (targetPos - tr->worldPosition).normalized();
            const f32 yaw  = std::atan2(dir.x, dir.z);
            const Quat targetRot = Quat::fromAxisAngle(Vec3::unitY(), yaw);
            tr->rotation = Quat::slerp(tr->rotation, targetRot, std::clamp(dt * turnRate, 0.0f, 1.0f));
            if (ctx.debug)
            {
                ctx.debug->drawLine(tr->worldPosition + Vec3{ 0.0f, 0.25f, 0.0f }, targetPos, Vec4(laserColor, 0.9f), false);
            }
        }
    }
}
