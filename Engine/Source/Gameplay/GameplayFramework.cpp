#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Gameplay/BuildSystem.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Physics/PhysicsWorld.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Renderer/DebugRenderer.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/UI/AcheronUI.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace acheron
{
    // Register built-in general-purpose engine base classes ONLY (game-specific directives live in user/sample modules!)
    ACH_REGISTER_CLASS(Vessel,              AcheronObject,  Vessel)
    ACH_REGISTER_CLASS(Avatar,              Vessel,         Avatar)
    ACH_REGISTER_CLASS(RealmDirective,      AcheronObject,  RealmDirective)
    ACH_REGISTER_CLASS(Actor,               AcheronObject,  Object)
    ACH_REGISTER_CLASS(GameMode,            AcheronObject,  RealmDirective)
    ACH_REGISTER_CLASS(FreeRoamDirective,   RealmDirective, RealmDirective)
    ACH_REGISTER_CLASS(ArenaTrialDirective, RealmDirective, RealmDirective)
    ACH_REGISTER_CLASS(DemolitionDirective, RealmDirective, RealmDirective)

    ecs::TransformComponent* Vessel::getTransform(GameplayContext& ctx) const
    {
        return (ctx.scene && m_entity.isValid()) ? ctx.scene->registry().tryGet<ecs::TransformComponent>(m_entity) : nullptr;
    }

    ecs::RigidBodyComponent* Vessel::getRigidBody(GameplayContext& ctx) const
    {
        return (ctx.scene && m_entity.isValid()) ? ctx.scene->registry().tryGet<ecs::RigidBodyComponent>(m_entity) : nullptr;
    }

    ecs::MeshRendererComponent* Vessel::getMeshRenderer(GameplayContext& ctx) const
    {
        return (ctx.scene && m_entity.isValid()) ? ctx.scene->registry().tryGet<ecs::MeshRendererComponent>(m_entity) : nullptr;
    }

    // =========================================================================
    // Avatar — AAA Third-Person Playable Character Base Class
    // =========================================================================
    void Avatar::onSpawn(GameplayContext& ctx)
    {
        if (const auto* tr = getTransform(ctx))
        {
            const Vec3 euler = tr->rotation.toEulerRadians();
            m_facingYaw = euler.y;
            m_camYaw    = euler.y;
        }
        m_verticalVel    = 0.0f;
        m_grounded       = true;
        m_jumpsRemaining = 1;
        m_aiming         = false;
        m_aimBlend       = 0.0f;
        m_crouching      = false;
        m_crouchBlend    = 0.0f;
        m_mantling       = false;
        m_grappling      = false;
        m_climbing       = false;
        m_climbWallEntity = ecs::kNullEntity;
        m_swimming       = false;
        m_dodgeTimer     = 0.0f;
        m_cameraTrauma   = 0.0f;
        m_strideDist     = 0.0f;
        m_activeInteractPrompt.clear();
    }

    Vec3 Avatar::lookDirection() const noexcept
    {
        const f32 cp = std::cos(m_camPitch);
        return Vec3{ std::sin(m_camYaw) * cp, std::sin(m_camPitch), std::cos(m_camYaw) * cp }.normalized();
    }

    void Avatar::onJump(GameplayContext& ctx)
    {
        m_verticalVel = jumpVelocity;
        m_grounded    = false;
        m_coyoteTimer = 0.0f;
        m_crouching   = false;
        if (ctx.audio)
        {
            const Vec3 pos = getTransform(ctx) ? getTransform(ctx)->worldPosition : Vec3::zero();
            ctx.audio->playEffect3D(SoundEffect::JumpImpulse, pos, 0.58f, 22.0f, 1.0f);
        }
    }

    bool Avatar::tryLedgeMantle(GameplayContext& ctx, const Vec3& fwdDir)
    {
        if (m_mantling || !ctx.physics || !ctx.assets || !ctx.scene) return false;
        const auto* tr = getTransform(ctx);
        if (!tr) return false;

        // Forward chest-height probe for a climbable stone wall or platform face
        const Vec3 chestOrigin = tr->position + Vec3{ 0.0f, 1.15f, 0.0f };
        const Ray fwdRay{ chestOrigin, fwdDir };
        const auto wallHit = PhysicsWorld::raycast(*ctx.scene, *ctx.assets, fwdRay, m_entity);
        if (!wallHit.hit || wallHit.distance > 1.05f || wallHit.distance < 0.25f) return false;

        // Probe downward 0.65m beyond wall face from above head to locate solid ledge top
        const Vec3 topProbeOrigin = tr->position + fwdDir * (wallHit.distance + 0.45f) + Vec3{ 0.0f, 2.55f, 0.0f };
        const Ray downRay{ topProbeOrigin, { 0.0f, -1.0f, 0.0f } };
        const auto ledgeHit = PhysicsWorld::raycast(*ctx.scene, *ctx.assets, downRay, m_entity);
        if (!ledgeHit.hit) return false;

        const f32 heightGain = ledgeHit.point.y - tr->position.y;
        if (heightGain < 0.55f || heightGain > 2.35f) return false;

        m_mantling       = true;
        m_mantleProgress = 0.0f;
        m_mantleStart    = tr->position;
        m_mantleTarget   = { topProbeOrigin.x, ledgeHit.point.y + 0.04f, topProbeOrigin.z };
        m_verticalVel    = 0.0f;
        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::JumpImpulse, tr->position, 0.5f, 18.0f, 0.85f);
        if (ctx.postBanner) ctx.postBanner("Ledge Mantle!");
        return true;
    }

    bool Avatar::tryGrappleAnchor(GameplayContext& ctx)
    {
        if (m_grappling || m_mantling || !ctx.scene) return false;
        const auto* tr = getTransform(ctx);
        if (!tr) return false;

        ecs::EntityId bestId = ecs::kNullEntity;
        f32 bestDistSq = 1e9f;
        Vec3 bestPos{};
        ecs::GrappleAnchorComponent bestAnchor{};

        ctx.scene->registry().each<ecs::TransformComponent, ecs::GrappleAnchorComponent>(
            [&](ecs::EntityId e, const auto& atr, const auto& ga) {
                if (!ga.enabled) return;
                const auto* tag = ctx.scene->registry().tryGet<ecs::TagComponent>(e);
                if (tag && !tag->active) return;
                const f32 dSq = (atr.worldPosition - tr->position).lengthSq();
                if (dSq <= ga.maxRange * ga.maxRange && dSq >= 4.0f && dSq < bestDistSq)
                {
                    bestDistSq = dSq;
                    bestId     = e;
                    bestPos    = atr.worldPosition;
                    bestAnchor = ga;
                }
            });

        if (!bestId.isValid()) return false;

        m_grappling       = true;
        m_grappleProgress = 0.0f;
        m_grappleStart    = tr->position;
        m_grappleAnchorPos = bestPos;
        m_grappleTarget   = bestAnchor.isZipline ? bestAnchor.ziplineEnd : (bestPos + Vec3{ 0.0f, 0.25f, 0.0f });
        m_verticalVel     = 0.0f;
        m_grounded        = false;
        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::BowRelease, tr->position, 0.72f, 28.0f, 0.82f);
        if (ctx.postBanner) ctx.postBanner(bestAnchor.isZipline ? "Zipline Engaged!" : "Grapple Ascent!");
        return true;
    }

    bool Avatar::tryLatchClimbWall(GameplayContext& ctx)
    {
        if (m_climbing || m_mantling || m_grappling || !ctx.scene) return false;
        auto* tr = getTransform(ctx);
        if (!tr) return false;

        ecs::EntityId bestId = ecs::kNullEntity;
        f32 bestDistSq = 1e9f;
        ctx.scene->registry().each<ecs::TransformComponent, ecs::ClimbableSurfaceComponent>(
            [&](ecs::EntityId e, const auto& ctr, const auto& cs) {
                if (!cs.enabled) return;
                const auto* tag = ctx.scene->registry().tryGet<ecs::TagComponent>(e);
                if (tag && !tag->active) return;
                const Vec3 d = tr->position - ctr.worldPosition;
                if (std::abs(d.x) <= cs.halfExtents.x + 1.25f &&
                    std::abs(d.y) <= cs.halfExtents.y + 1.50f &&
                    std::abs(d.z) <= cs.halfExtents.z + 1.45f)
                {
                    const f32 dSq = d.lengthSq();
                    if (dSq < bestDistSq) { bestDistSq = dSq; bestId = e; }
                }
            });

        if (!bestId.isValid()) return false;
        m_climbing        = true;
        m_climbWallEntity = bestId;
        m_grounded        = false;
        m_verticalVel     = 0.0f;
        m_crouching       = false;
        EmberVFXSystem::triggerWorldBurst(*ctx.scene, tr->position + Vec3{ 0.0f, 1.3f, 0.0f }, EmberPreset::ArcaneSparks, 14);
        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::CollisionLight, tr->position, 0.7f, 24.0f, 1.2f);
        if (ctx.postBanner) ctx.postBanner("Ice-Axe Latched! [WASD: Climb | Space: Leap Up | C: Release]");
        return true;
    }

    void Avatar::triggerEnemyRagdoll(Scene& scene, ecs::EntityId target, const Vec3& impulseDir)
    {
        auto& reg = scene.registry();
        if (!reg.isAlive(target)) return;
        if (auto* nav = reg.tryGet<ecs::NavAgentComponent>(target)) nav->enabled = false;
        if (auto* anim = reg.tryGet<ecs::AnimatorComponent>(target)) anim->playing = false;

        // Convert defeated enemy into a tumbling dynamic physics ragdoll collapse!
        ecs::RigidBodyComponent* rb = reg.tryGet<ecs::RigidBodyComponent>(target);
        if (!rb)
        {
            rb = &reg.emplace<ecs::RigidBodyComponent>(target);
        }
        rb->setType(ecs::BodyType::Dynamic);
        rb->setMass(75.0f);
        rb->useGravity     = true;
        rb->freezeRotation = false;
        rb->linearDamping  = 0.25f;
        rb->angularDamping = 0.35f;
        rb->wake();

        const Vec3 dir = (impulseDir.lengthSq() > 1e-4f) ? impulseDir.normalized() : Vec3{ 0.0f, 0.2f, 1.0f };
        rb->applyImpulse((dir * 4.5f + Vec3{ 0.0f, 2.8f, 0.0f }) * rb->mass);
        rb->angularVelocity = Vec3{ dir.z * 3.8f, 1.6f, -dir.x * 3.8f };
    }

    bool Avatar::tryVaultOrBarricade(GameplayContext& ctx, bool pressSpace, bool pressInteract)
    {
        if (m_mantling || m_grappling || !ctx.scene) return false;
        auto* tr = getTransform(ctx);
        if (!tr) return false;

        ecs::EntityId bestId = ecs::kNullEntity;
        f32 bestDistSq = 1e9f;
        ctx.scene->registry().each<ecs::TransformComponent, ecs::VaultableComponent>(
            [&](ecs::EntityId e, const auto& vtr, const auto& vc) {
                const auto* tag = ctx.scene->registry().tryGet<ecs::TagComponent>(e);
                if (tag && !tag->active) return;
                const f32 dSq = (vtr.worldPosition - tr->position).lengthSq();
                if (dSq <= vc.interactRadius * vc.interactRadius && dSq < bestDistSq)
                {
                    bestDistSq = dSq;
                    bestId = e;
                }
            });

        if (!bestId.isValid()) return false;
        auto& vc  = ctx.scene->registry().get<ecs::VaultableComponent>(bestId);
        auto& vtr = ctx.scene->registry().get<ecs::TransformComponent>(bestId);

        // [E] Drop a heavy wooden Barricade Pallet to block corridors & stun nearby Hunters!
        if (pressInteract && vc.isBarricade && !vc.dropped)
        {
            vc.dropped = true;
            vtr.rotation = (vtr.rotation * Quat::fromEulerDegrees({ 78.0f, 0.0f, 0.0f })).normalized();
            vtr.position.y = ctx.scene->sampleGroundHeight(vtr.position.x, vtr.position.z) + 0.55f;
            EmberVFXSystem::triggerWorldBurst(*ctx.scene, vtr.worldPosition, EmberPreset::ArcaneSparks, 22);
            if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::CollisionHeavy, vtr.worldPosition, 0.88f, 34.0f, 0.85f);

            // Stun any hostile Hunter AI within 4.2m of the falling barricade!
            bool stunned = false;
            ctx.scene->registry().each<ecs::TransformComponent, ecs::NavAgentComponent>(
                [&](ecs::EntityId, const auto& ntr, auto& nav) {
                    if (nav.hostileToAvatar && (ntr.worldPosition - vtr.worldPosition).length() < 4.2f)
                    {
                        nav.attackCooldown = 3.0f;
                        nav.alertTimer     = 0.0f;
                        nav.aiState        = ecs::AiState::Investigate;
                        stunned = true;
                    }
                });
            if (ctx.addScore) ctx.addScore(stunned ? 120 : 40);
            if (ctx.postBanner) ctx.postBanner(stunned ? "BARRICADE STUN! Hunter Staggered (+120)" : "Barricade Dropped! Path Blocked (+40)");
            return true;
        }

        // [Space] Smooth Vault across ruin window or dropped barricade!
        if (pressSpace && (!vc.isBarricade || vc.dropped))
        {
            Vec3 crossDir = vtr.worldPosition - tr->position;
            crossDir.y = 0.0f;
            if (crossDir.lengthSq() < 1e-4f) crossDir = Vec3{ std::sin(m_facingYaw), 0.0f, std::cos(m_facingYaw) };
            crossDir = crossDir.normalized();

            m_mantling       = true;
            m_mantleProgress = 0.0f;
            m_mantleStart    = tr->position;
            const Vec3 landPos = vtr.worldPosition + crossDir * 1.45f;
            m_mantleTarget   = { landPos.x, ctx.scene->sampleGroundHeight(landPos.x, landPos.z) + 0.02f, landPos.z };
            m_verticalVel    = 0.0f;
            if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::JumpImpulse, tr->position, 0.55f, 20.0f, 1.15f);
            if (ctx.postBanner) ctx.postBanner("Quick Vault!");
            return true;
        }
        return false;
    }

    void Avatar::fireHitscanWeapon(GameplayContext& ctx, i32 pellets, f32 spreadRad, f32 damagePerPellet, f32 range, const Vec4& tracerColor)
    {
        const auto* tr = getTransform(ctx);
        if (!tr || !ctx.scene) return;

        const Vec3 baseDir = lookDirection();
        const Vec3 right = Vec3::cross(Vec3::unitY(), baseDir).normalized();
        const Vec3 up    = Vec3::cross(baseDir, right).normalized();
        const Vec3 muzzle = tr->position + Vec3{ 0.0f, m_crouching ? 1.05f : 1.48f, 0.0f } + baseDir * 0.85f;

        EmberVFXSystem::triggerWorldBurst(*ctx.scene, muzzle, EmberPreset::Campfire, pellets > 1 ? 14 : 6);

        for (i32 p = 0; p < pellets; ++p)
        {
            // Deterministic golden-angle spread pattern for crisp multi-pellet shotgun fans
            f32 sx = 0.0f, sy = 0.0f;
            if (spreadRad > 1e-5f && pellets > 1)
            {
                const f32 ang = static_cast<f32>(p) * 2.39996f + ctx.elapsedTime * 7.3f;
                const f32 rad = spreadRad * std::sqrt((static_cast<f32>(p) + 0.5f) / static_cast<f32>(pellets));
                sx = std::cos(ang) * rad;
                sy = std::sin(ang) * rad;
            }
            const Vec3 dir = (baseDir + right * sx + up * sy).normalized();
            Vec3 impactPos = muzzle + dir * range;

            if (ctx.physics && ctx.assets)
            {
                const auto hit = PhysicsWorld::raycast(*ctx.scene, *ctx.assets, Ray{ muzzle, dir }, m_entity);
                if (hit.hit && hit.distance <= range)
                {
                    impactPos = hit.point;

                    // 1. Damage hostile combatant
                    if (auto* stats = ctx.scene->registry().tryGet<ecs::CombatStatsComponent>(hit.entity); stats && stats->isHostile)
                    {
                        const f32 prevInv = stats->invulnTimer;
                        if (p > 0) stats->invulnTimer = 0.0f; // Allow multi-pellet shotgun bursts to register all pellets
                        const f32 dmg = stats->applyDamage(damagePerPellet);
                        if (p > 0) stats->invulnTimer = prevInv;

                        if (dmg > 0.0f)
                        {
                            EmberVFXSystem::triggerWorldBurst(*ctx.scene, hit.point, EmberPreset::ArcaneSparks, 12);
                            if (p == 0 && ctx.audio) ctx.audio->playEffect3D(SoundEffect::EnemyHit, hit.point, 0.78f, 34.0f, 1.05f);
                            if (!stats->isAlive())
                            {
                                triggerEnemyRagdoll(*ctx.scene, hit.entity, dir);
                                if (ctx.addScore) ctx.addScore(150);
                                if (ctx.postBanner) ctx.postBanner("Target Eliminated! (+150)");
                            }
                        }
                    }
                    // 2. Damage & shatter DestructibleComponent props / walls / trees!
                    else if (auto* dest = ctx.scene->registry().tryGet<ecs::DestructibleComponent>(hit.entity); dest && !dest->shattered)
                    {
                        if (dest->applyDamage(damagePerPellet * 1.15f))
                        {
                            ctx.scene->shatterDestructible(hit.entity, dir, *ctx.assets, &ctx);
                        }
                        else if (p == 0)
                        {
                            EmberVFXSystem::triggerWorldBurst(*ctx.scene, hit.point, EmberPreset::ArcaneSparks, 8);
                        }
                    }
                    // 3. Stamp Deferred Bullet Crater Decal on solid impact (primary pellet only)
                    else if (p == 0)
                    {
                        static u32 s_craterSlot = 0;
                        const std::string cname = "BulletCrater_" + std::to_string((s_craterSlot++) % 16);
                        auto decId = ctx.scene->findEntityByName(cname);
                        if (!decId.isValid())
                        {
                            decId = ctx.scene->createEntity(cname);
                            ctx.scene->registry().emplace<ecs::DecalComponent>(decId, ecs::DecalComponent{
                                .kind = ecs::DecalKind::BulletCrater,
                                .color = { 0.14f, 0.12f, 0.10f, 0.92f },
                                .emissiveColor = { 1.0f, 0.45f, 0.12f },
                                .emissiveStrength = 1.4f,
                                .enabled = true
                            });
                        }
                        if (auto* dtr = ctx.scene->registry().tryGet<ecs::TransformComponent>(decId))
                        {
                            dtr->position = hit.point;
                            dtr->scale    = { 0.72f, 0.72f, 0.72f };
                        }
                    }
                }
            }

            if (ctx.debug)
            {
                ctx.debug->drawLine(muzzle, impactPos, tracerColor, false);
            }
        }
    }

    void Avatar::onPrimaryAction(GameplayContext& ctx)
    {
        const auto* tr = getTransform(ctx);
        if (!tr || !ctx.scene) return;
        const Vec3 dir = lookDirection();
        const Vec3 muzzle = tr->position + Vec3{ 0.0f, m_crouching ? 1.05f : 1.50f, 0.0f } + dir * 0.9f;

        // If aiming Bow (or carrying Arrows in Inventory), fire a precision Aether Arrow!
        auto* inv = ctx.scene->registry().tryGet<ecs::InventoryComponent>(m_entity);
        if (m_aiming && inv && inv->countOf("Arrows") > 0)
        {
            inv->consumeItem("Arrows", 1);
            addCameraTrauma(0.24f);
            if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::BowRelease, muzzle, 0.72f, 26.0f, 1.05f);

            Vec3 impactPos = muzzle + dir * 36.0f;
            if (ctx.physics && ctx.assets)
            {
                const auto hit = PhysicsWorld::raycast(*ctx.scene, *ctx.assets, Ray{ muzzle, dir }, m_entity);
                if (hit.hit && hit.distance < 48.0f)
                {
                    impactPos = hit.point;
                    // Damage hostile enemies struck by the arrow!
                    if (auto* stats = ctx.scene->registry().tryGet<ecs::CombatStatsComponent>(hit.entity); stats && stats->isHostile)
                    {
                        const f32 dmg = stats->applyDamage(42.0f);
                        if (dmg > 0.0f)
                        {
                            EmberVFXSystem::triggerWorldBurst(*ctx.scene, hit.point, EmberPreset::ArcaneSparks, 32);
                            if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::EnemyHit, hit.point, 0.82f, 34.0f, 1.0f);
                            if (!stats->isAlive())
                            {
                                triggerEnemyRagdoll(*ctx.scene, hit.entity, dir);
                                if (ctx.addScore) ctx.addScore(150);
                                if (ctx.postBanner) ctx.postBanner("Guardian Defeated! (+150)");
                            }
                            else if (ctx.postBanner)
                            {
                                ctx.postBanner("Arrow Hit! Enemy HP: " + std::to_string(static_cast<i32>(stats->hp)) + "/" + std::to_string(static_cast<i32>(stats->maxHp)));
                            }
                        }
                    }
                    // Acheron 9.0: Physics Rope-Arrow Tether! Shooting a RopeTetherComponent attaches a pulling cable!
                    if (auto* rt = ctx.scene->registry().tryGet<ecs::RopeTetherComponent>(hit.entity); rt && rt->enabled && !rt->tethered)
                    {
                        rt->tethered       = true;
                        rt->anchorWorldPos = tr->worldPosition + Vec3{ 0.0f, 1.25f, 0.0f };
                        EmberVFXSystem::triggerWorldBurst(*ctx.scene, hit.point, EmberPreset::ArcaneSparks, 30);
                        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::LeverPull, hit.point, 0.88f, 36.0f, 0.92f);
                        if (ctx.addScore) ctx.addScore(120);
                        if (ctx.postBanner) ctx.postBanner("ROPE ARROW TETHERED! Winch Mechanism Pulling Open (+120)");
                    }
                    // Damage & shatter Destructible props struck by Aether Arrow!
                    if (auto* dest = ctx.scene->registry().tryGet<ecs::DestructibleComponent>(hit.entity); dest && !dest->shattered)
                    {
                        if (dest->applyDamage(48.0f))
                        {
                            ctx.scene->shatterDestructible(hit.entity, dir, *ctx.assets, &ctx);
                        }
                    }
                    // Shooting an ancient lever or unlit brazier triggers it from afar!
                    if (auto* ic = ctx.scene->registry().tryGet<ecs::InteractableComponent>(hit.entity); ic && !ic->used)
                    {
                        if (ic->action == ecs::InteractActionKind::LightBrazier || ic->action == ecs::InteractActionKind::ToggleDoor)
                        {
                            ic->used = true;
                            if (ic->action == ecs::InteractActionKind::LightBrazier)
                            {
                                if (auto* em = ctx.scene->registry().tryGet<ecs::EmberEmitterComponent>(hit.entity)) em->settings.enabled = true;
                                if (auto* lg = ctx.scene->registry().tryGet<ecs::LightComponent>(hit.entity)) lg->enabled = true;
                                if (ctx.postBanner) ctx.postBanner("Brazier Ignited with Arrow!");
                            }
                            else if (!ic->targetEntityName.empty())
                            {
                                const auto door = ctx.scene->findEntityByName(ic->targetEntityName);
                                if (door.isValid())
                                {
                                    if (auto* dtr = ctx.scene->registry().tryGet<ecs::TransformComponent>(door)) dtr->position.y += 4.6f;
                                    if (auto* dtg = ctx.scene->registry().tryGet<ecs::TagComponent>(door)) dtg->tag = "DoorOpen";
                                    if (ctx.postBanner) ctx.postBanner("Ancient Mechanism Triggered by Arrow!");
                                }
                            }
                            if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::LeverPull, hit.point, 0.8f, 36.0f, 1.0f);
                        }
                    }
                }
            }
            EmberVFXSystem::triggerWorldBurst(*ctx.scene, impactPos, EmberPreset::ArcaneSparks, 22);
            if (ctx.debug) ctx.debug->drawLine(muzzle, impactPos, { 0.35f, 0.96f, 1.0f, 1.0f }, false);
            return;
        }
        else if (m_aiming && inv && inv->countOf("Arrows") <= 0)
        {
            if (ctx.postBanner) ctx.postBanner("Out of Arrows! Press [K] to Craft from Wood.");
            return;
        }

        if (!ctx.launchOrb) return;
        addCameraTrauma(0.14f);
        ctx.launchOrb(muzzle, dir);
    }

    void Avatar::onTick(GameplayContext& ctx, f32 dt)
    {
        auto* tr = getTransform(ctx);
        if (!tr || !ctx.input) return;

        m_shakeClock += dt;
        m_cameraTrauma = (std::max)(0.0f, m_cameraTrauma - dt * 1.65f);

        // Update CombatStats timers & passive stamina regeneration
        auto* stats = ctx.scene ? ctx.scene->registry().tryGet<ecs::CombatStatsComponent>(m_entity) : nullptr;
        auto* wpn   = ctx.scene ? ctx.scene->registry().tryGet<ecs::WeaponLoadoutComponent>(m_entity) : nullptr;
        auto* inv   = ctx.scene ? ctx.scene->registry().tryGet<ecs::InventoryComponent>(m_entity) : nullptr;
        if (stats)
        {
            if (stats->invulnTimer > 0.0f)   stats->invulnTimer   = (std::max)(0.0f, stats->invulnTimer - dt);
            if (stats->hitFlashTimer > 0.0f) stats->hitFlashTimer = (std::max)(0.0f, stats->hitFlashTimer - dt);
        }
        if (wpn)
        {
            wpn->fireCooldown     = (std::max)(0.0f, wpn->fireCooldown - dt);
            wpn->muzzleFlashTimer = (std::max)(0.0f, wpn->muzzleFlashTimer - dt);
        }

        // Check if player is currently in an active Horror Skill-Check QTE (reserve Space for QTE!)
        bool skillCheckActiveNow = false;
        if (ctx.scene)
        {
            ctx.scene->registry().each<ecs::ObjectiveComponent>([&](ecs::EntityId, const ecs::ObjectiveComponent& obj) {
                if (obj.playerWorking && obj.skillCheckActive) skillCheckActiveNow = true;
            });
        }

        // Mouse look while RMB held (or when aiming)
        if (!ctx.inputCapturedByUi && ctx.input->isMouseDown(MouseButton::Right))
        {
            const Vec2 md = ctx.input->mouseDelta();
            const f32 sens = m_aiming ? 0.0020f : 0.0032f;
            m_camYaw   += md.x * sens;
            m_camPitch  = std::clamp(m_camPitch - md.y * sens, -1.15f, 0.85f);
        }

        if (!ctx.inputCapturedByUi)
        {
            if (ctx.input->isKeyPressed('V'))
            {
                firstPerson = !firstPerson;
                if (ctx.postBanner) ctx.postBanner(firstPerson ? "Camera: First-Person View" : "Camera: Third-Person Rig");
            }
            if (ctx.input->isKeyPressed('C'))
            {
                m_crouching = !m_crouching;
                if (ctx.postBanner) ctx.postBanner(m_crouching ? "Crouch Active" : "Standing Stance");
            }

            // Sample Action-Game Input Kit (strictly opt-in via enableSampleActionKit; disabled on clean general-purpose Avatars!)
            if (enableSampleActionKit)
            {
                if (ctx.input->isKeyPressed('Q'))
                {
                    m_aiming = !m_aiming;
                    if (m_aiming && wpn) wpn->buildMode = false;
                    if (ctx.postBanner) ctx.postBanner(m_aiming ? "Precision Aim Mode [LMB: Fire | Q: Exit]" : "Exploration Stance");
                }
                if (wpn && ctx.input->isKeyPressed('B'))
                {
                    wpn->buildMode = !wpn->buildMode;
                    if (wpn->buildMode) m_aiming = false;
                    if (ctx.audio) ctx.audio->playEffect(SoundEffect::UiClick, 0.55f, wpn->buildMode ? 1.25f : 0.9f);
                    if (ctx.postBanner)
                    {
                        ctx.postBanner(wpn->buildMode
                            ? "TACTICAL BUILD MODE [1:Wall 2:Floor 3:Ramp 4:Roof | R:Rotate | LMB:Place]"
                            : "Combat Mode Restored");
                    }
                }
                if (wpn && ctx.input->isKeyPressed('L'))
                {
                    wpn->flashlightOn = !wpn->flashlightOn;
                    if (ctx.audio) ctx.audio->playEffect(SoundEffect::UiClick, 0.6f, wpn->flashlightOn ? 1.35f : 0.78f);
                    if (ctx.postBanner) ctx.postBanner(wpn->flashlightOn ? "Volumetric Flashlight: ON" : "Volumetric Flashlight: OFF");
                }
                if (wpn)
                {
                    if (wpn->buildMode)
                    {
                        if (ctx.input->isKeyPressed('1')) wpn->buildPieceKind = 0;
                        if (ctx.input->isKeyPressed('2')) wpn->buildPieceKind = 1;
                        if (ctx.input->isKeyPressed('3')) wpn->buildPieceKind = 2;
                        if (ctx.input->isKeyPressed('4')) wpn->buildPieceKind = 3;
                        if (ctx.input->isKeyPressed('R'))
                        {
                            wpn->buildYawDeg = std::fmod(wpn->buildYawDeg + 90.0f, 360.0f);
                            if (ctx.audio) ctx.audio->playEffect(SoundEffect::UiClick, 0.45f, 1.1f);
                        }
                    }
                    else
                    {
                        auto setWpn = [&](ecs::WeaponKind wk, const char* label) {
                            wpn->activeWeapon = wk;
                            if (ctx.audio) ctx.audio->playEffect(SoundEffect::UiClick, 0.45f, 1.05f);
                            if (ctx.postBanner) ctx.postBanner(std::string("Equipped: ") + label);
                        };
                        if (ctx.input->isKeyPressed('1')) setWpn(ecs::WeaponKind::Pickaxe,      "Harvesting Pickaxe [LMB: Harvest / Smash]");
                        if (ctx.input->isKeyPressed('2')) setWpn(ecs::WeaponKind::AssaultRifle, "Pulse Assault Rifle [LMB: Rapid Fire]");
                        if (ctx.input->isKeyPressed('3')) setWpn(ecs::WeaponKind::Shotgun,      "Tactical Breacher Shotgun [LMB: 8-Pellet Blast]");
                        if (ctx.input->isKeyPressed('4')) setWpn(ecs::WeaponKind::RecurveBow,   "Aether Recurve Bow [Q: Aim | LMB: Shoot]");
                    }
                }
                if (ctx.input->isKeyPressed('K') && inv)
                {
                    if (inv->craftArrows())
                    {
                        if (ctx.audio) ctx.audio->playEffect(SoundEffect::RelicChime, 0.55f, 1.15f);
                        if (ctx.postBanner) ctx.postBanner("Crafted +4 Arrows (Arrows: " + std::to_string(inv->countOf("Arrows")) + ")");
                    }
                    else if (ctx.postBanner)
                    {
                        ctx.postBanner("Need 1 Wood to Craft Arrows!");
                    }
                }
                if (ctx.input->isKeyPressed('E'))
                {
                    if (!tryLatchClimbWall(ctx))
                    {
                        if (!tryVaultOrBarricade(ctx, false, true))
                        {
                            (void)tryGrappleAnchor(ctx);
                        }
                    }
                }
            }
        }

        // Smooth blends for Bow Aim Zoom & Crouch
        m_aimBlend    += ((m_aiming ? 1.0f : 0.0f)    - m_aimBlend)    * std::clamp(dt * 11.0f, 0.0f, 1.0f);
        m_crouchBlend += ((m_crouching ? 1.0f : 0.0f) - m_crouchBlend) * std::clamp(dt * 10.0f, 0.0f, 1.0f);

        // Active Ice-Axe Crag Wall Climbing Locomotion!
        if (m_climbing && ctx.scene)
        {
            if (!ctx.scene->registry().isAlive(m_climbWallEntity))
            {
                m_climbing = false;
            }
            else
            {
                const auto& ctr = ctx.scene->registry().get<ecs::TransformComponent>(m_climbWallEntity);
                const auto* csc = ctx.scene->registry().tryGet<ecs::ClimbableSurfaceComponent>(m_climbWallEntity);
                if (!csc || !csc->enabled)
                {
                    m_climbing = false;
                }
                else
                {
                    const Vec3 wallN = ctr.worldRotation.rotate(csc->wallNormal).normalized();
                    const Vec3 wallRight = Vec3::cross(Vec3::unitY(), wallN).normalized();
                    f32 climbU = 0.0f, climbV = 0.0f;
                    if (!ctx.inputCapturedByUi)
                    {
                        if (ctx.input->isKeyDown('W')) climbV += 1.0f;
                        if (ctx.input->isKeyDown('S')) climbV -= 1.0f;
                        if (ctx.input->isKeyDown('D')) climbU += 1.0f;
                        if (ctx.input->isKeyDown('A')) climbU -= 1.0f;
                        if (ctx.input->isKeyPressed('C'))
                        {
                            m_climbing = false;
                            if (ctx.postBanner) ctx.postBanner("Released Crag Wall");
                        }
                        else if (ctx.input->isKeyPressed(VK_SPACE))
                        {
                            // Leap up & over the top crag edge!
                            m_climbing    = false;
                            m_verticalVel = jumpVelocity * 1.15f;
                            tr->position -= wallN * 0.65f;
                            if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::JumpImpulse, tr->position, 0.65f, 22.0f, 1.1f);
                        }
                    }
                    if (m_climbing)
                    {
                        tr->position += (wallRight * climbU + Vec3::unitY() * climbV) * (csc->climbSpeed * dt);
                        // Keep clamped cleanly along the crag wall surface bounds
                        const f32 minY = ctr.worldPosition.y - csc->halfExtents.y;
                        const f32 maxY = ctr.worldPosition.y + csc->halfExtents.y;
                        if (tr->position.y >= maxY - 0.15f)
                        {
                            // Auto-mantle onto the top cliff ledge!
                            m_climbing       = false;
                            m_mantling       = true;
                            m_mantleProgress = 0.0f;
                            m_mantleStart    = tr->position;
                            m_mantleTarget   = tr->position - wallN * 1.25f + Vec3{ 0.0f, 0.55f, 0.0f };
                            if (ctx.postBanner) ctx.postBanner("Crested Crag Ledge!");
                        }
                        else
                        {
                            tr->position.y = std::clamp(tr->position.y, minY, maxY);
                            m_facingYaw = std::atan2(-wallN.x, -wallN.z);
                            tr->rotation = Quat::fromAxisAngle(Vec3::unitY(), m_facingYaw);
                            m_planarSpeed = std::sqrt(climbU * climbU + climbV * climbV) * csc->climbSpeed;
                        }
                    }
                    return;
                }
            }
        }

        // Active Grapple / Zipline Swing Traversal!
        if (m_grappling)
        {
            m_grappleProgress += dt * 1.65f;
            const f32 u = std::clamp(m_grappleProgress, 0.0f, 1.0f);
            const f32 smooth = u * u * (3.0f - 2.0f * u);
            Vec3 p = Vec3::lerp(m_grappleStart, m_grappleTarget, smooth);
            p.y += std::sin(u * kPi) * 1.45f;
            tr->position = p;
            m_planarSpeed = 12.0f;
            if (ctx.debug)
            {
                ctx.debug->drawLine(tr->position + Vec3{ 0.0f, 1.45f, 0.0f }, m_grappleAnchorPos, { 0.25f, 0.95f, 1.0f, 1.0f }, true);
            }
            if (m_grappleProgress >= 1.0f)
            {
                m_grappling   = false;
                m_grounded    = true;
                m_verticalVel = 0.0f;
                if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::CollisionLight, tr->position, 0.5f, 20.0f, 1.0f);
            }
            return;
        }

        // Active Ledge Mantle animation
        if (m_mantling)
        {
            m_mantleProgress += dt * 2.8f;
            const f32 u = std::clamp(m_mantleProgress, 0.0f, 1.0f);
            const f32 smooth = u * u * (3.0f - 2.0f * u);
            Vec3 p = Vec3::lerp(m_mantleStart, m_mantleTarget, smooth);
            p.y += std::sin(u * kPi) * 0.28f;
            tr->position = p;
            m_planarSpeed = 3.0f;
            if (m_mantleProgress >= 1.0f)
            {
                m_mantling   = false;
                m_grounded   = true;
                m_verticalVel = 0.0f;
            }
            return;
        }

        // Compute planar move input relative to camera yaw
        Vec3 fwd{ std::sin(m_camYaw), 0.0f, std::cos(m_camYaw) };
        Vec3 rgt{ std::cos(m_camYaw), 0.0f, -std::sin(m_camYaw) };
        Vec3 moveDir{ 0.0f };
        bool sprinting = false;

        if (!ctx.inputCapturedByUi)
        {
            if (ctx.input->isKeyDown('W')) moveDir += fwd;
            if (ctx.input->isKeyDown('S')) moveDir -= fwd;
            if (ctx.input->isKeyDown('D')) moveDir += rgt;
            if (ctx.input->isKeyDown('A')) moveDir -= rgt;
            sprinting = ctx.input->isKeyDown(VK_SHIFT) && !m_aiming && !m_crouching;

            // Dodge Roll on Left Alt or X (uses stamina, grants brief invulnerability!)
            if ((ctx.input->isKeyPressed(VK_MENU) || ctx.input->isKeyPressed('X')) && m_dodgeTimer <= 0.0f && m_grounded)
            {
                const bool enoughStam = (!stats || stats->stamina >= 22.0f);
                if (enoughStam)
                {
                    if (stats)
                    {
                        stats->stamina = (std::max)(0.0f, stats->stamina - 22.0f);
                        stats->invulnTimer = (std::max)(stats->invulnTimer, 0.45f);
                    }
                    m_dodgeTimer = 0.34f;
                    m_dodgeDir   = (moveDir.lengthSq() > 1e-4f) ? moveDir.normalized() : fwd;
                    if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::JumpImpulse, tr->position, 0.55f, 18.0f, 0.78f);
                    if (ctx.scene) EmberVFXSystem::triggerWorldBurst(*ctx.scene, tr->position + Vec3{ 0, 0.5f, 0 }, EmberPreset::DashShockwave, 18);
                }
            }
        }

        if (m_dodgeTimer > 0.0f)
        {
            m_dodgeTimer = (std::max)(0.0f, m_dodgeTimer - dt);
            tr->position += m_dodgeDir * (13.5f * dt);
            m_planarSpeed = 13.5f;
            m_facingYaw   = std::atan2(m_dodgeDir.x, m_dodgeDir.z);
            tr->rotation  = Quat::fromAxisAngle(Vec3::unitY(), m_facingYaw);
        }
        else
        {
            f32 targetSpd = sprinting ? sprintSpeed : walkSpeed;
            if (m_crouching) targetSpd *= 0.52f;
            else if (m_aiming) targetSpd *= 0.56f;

            if (stats)
            {
                if (sprinting && moveDir.lengthSq() > 1e-4f)
                {
                    stats->stamina = (std::max)(0.0f, stats->stamina - 14.0f * dt);
                    if (stats->stamina <= 1.0f) targetSpd = walkSpeed;
                }
                else
                {
                    stats->stamina = (std::min)(stats->maxStamina, stats->stamina + 20.0f * dt);
                }
            }

            if (moveDir.lengthSq() > 1e-4f)
            {
                moveDir = moveDir.normalized();
                tr->position += moveDir * (targetSpd * dt);
                m_planarSpeed = targetSpd;

                const f32 desiredYaw = (firstPerson || m_aiming) ? m_camYaw : std::atan2(moveDir.x, moveDir.z);
                f32 diff = desiredYaw - m_facingYaw;
                while (diff >  kPi) diff -= kTwoPi;
                while (diff < -kPi) diff += kTwoPi;
                m_facingYaw += diff * std::clamp(dt * 12.0f, 0.0f, 1.0f);
                tr->rotation = Quat::fromAxisAngle(Vec3::unitY(), m_facingYaw);

                // Attempt automatic ledge mantle when airborne and moving into a climbable ruin edge
                if (!m_grounded && m_verticalVel < 3.5f)
                {
                    tryLedgeMantle(ctx, moveDir);
                }
            }
            else
            {
                m_planarSpeed = 0.0f;
                if (firstPerson || m_aiming)
                {
                    m_facingYaw = m_camYaw;
                    tr->rotation = Quat::fromAxisAngle(Vec3::unitY(), m_facingYaw);
                }
            }
        }

        // Surface-Aware 3D Spatial Footsteps!
        if (m_grounded && m_planarSpeed > 0.6f && ctx.audio && ctx.scene)
        {
            m_strideDist += m_planarSpeed * dt;
            const f32 stepLen = (m_planarSpeed > walkSpeed * 1.2f) ? 2.25f : 1.70f;
            if (m_strideDist >= stepLen)
            {
                m_strideDist = 0.0f;
                const auto& env = ctx.scene->environment();
                SoundEffect stepSfx = SoundEffect::FootstepStone;
                if (tr->position.y < env.waterLevel + 0.25f)
                    stepSfx = SoundEffect::FootstepWater;
                else if (env.snowCoverage > 0.30f)
                    stepSfx = SoundEffect::FootstepSnow;
                const f32 pitch = 0.92f + 0.16f * std::sin(ctx.elapsedTime * 17.3f);
                ctx.audio->playEffect3D(stepSfx, tr->position, m_crouching ? 0.18f : 0.36f, 16.0f, pitch);
            }
        }

        // Ground height query (sculpted heightfield landscape + ground plane + downward raycast against platforms)
        f32 floorY = ctx.scene->sampleGroundHeight(tr->position.x, tr->position.z);
        if (ctx.physics && ctx.assets)
        {
            const Ray downRay{ tr->position + Vec3{ 0.0f, 0.85f, 0.0f }, { 0.0f, -1.0f, 0.0f } };
            const auto hit = PhysicsWorld::raycast(*ctx.scene, *ctx.assets, downRay, m_entity);
            if (hit.hit && hit.distance <= 1.25f)
            {
                floorY = (std::max)(floorY, hit.point.y);
            }
        }

        // Gravity & Jump (with Coyote Time)
        if (m_grounded) m_coyoteTimer = 0.14f;
        else m_coyoteTimer = (std::max)(0.0f, m_coyoteTimer - dt);

        if (!ctx.inputCapturedByUi && !skillCheckActiveNow && ctx.input->isKeyPressed(VK_SPACE))
        {
            if (!tryVaultOrBarricade(ctx, true, false))
            {
                if (m_grounded || m_coyoteTimer > 0.0f || m_jumpsRemaining > 0)
                {
                    if (!m_grounded && m_coyoteTimer <= 0.0f) --m_jumpsRemaining;
                    onJump(ctx);
                }
            }
        }

        // Buoyant Underwater Swimming & Diving Mode whenever submerged below waterLevel!
        const f32 waterY = ctx.scene->environment().waterLevel;
        m_swimming = (tr->position.y < waterY - 0.55f);

        if (m_swimming)
        {
            m_grounded = false;
            m_verticalVel *= std::exp(-5.0f * dt);
            f32 swimVert = 0.0f;
            if (!ctx.inputCapturedByUi)
            {
                if (ctx.input->isKeyDown(VK_SPACE)) swimVert += 3.4f;
                if (ctx.input->isKeyDown('C'))      swimVert -= 3.2f;
            }
            // Gentle natural buoyancy toward water surface unless diving
            const f32 targetY = (std::min)(waterY - 0.48f, tr->position.y + (swimVert + 0.35f) * dt);
            tr->position.y = (std::max)(floorY + 0.05f, targetY);
        }
        else
        {
            const f32 gravY = ctx.scene->environment().gravity.y;
            m_verticalVel += gravY * dt;
            tr->position.y += m_verticalVel * dt;

            if (tr->position.y <= floorY)
            {
                tr->position.y = floorY;
                if (m_verticalVel < -4.2f)
                {
                    addCameraTrauma(std::clamp((-m_verticalVel - 4.2f) * 0.055f, 0.08f, 0.45f));
                    if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::CollisionLight, tr->position, 0.38f, 18.0f, 1.05f);
                }
                m_verticalVel = 0.0f;
                m_grounded    = true;
                m_jumpsRemaining = 1;
            }
            else if (tr->position.y > floorY + 0.08f)
            {
                m_grounded = false;
            }
        }

        // Draw Live 3D Ballistic Bow Trajectory Arc when Aiming!
        if (m_aiming && ctx.debug)
        {
            const Vec3 dir = lookDirection();
            Vec3 prevPt = tr->position + Vec3{ 0.0f, m_crouching ? 1.05f : 1.50f, 0.0f } + dir * 0.85f;
            const Vec3 v0 = dir * 28.0f;
            for (int seg = 1; seg <= 14; ++seg)
            {
                const f32 t = static_cast<f32>(seg) * 0.065f;
                const Vec3 pt = prevPt + (v0 + Vec3{ 0.0f, -4.2f * t, 0.0f }) * 0.065f;
                const f32 fade = 1.0f - static_cast<f32>(seg) / 16.0f;
                ctx.debug->drawLine(prevPt, pt, { 0.28f, 0.96f, 1.0f, fade }, true);
                prevPt = pt;
            }
        }

        // Live 3D Tactical Grid Building Hologram & Placement!
        if (wpn && wpn->buildMode && ctx.scene)
        {
            const BuildPreview pv = BuildSystem::computePreview(
                tr->position, lookDirection(), wpn->buildPieceKind, wpn->buildYawDeg, *ctx.scene, inv);
            if (ctx.debug) BuildSystem::drawHologram(pv, *ctx.debug);

            if (!ctx.inputCapturedByUi && ctx.input->isMousePressed(MouseButton::Left) && ctx.assets)
            {
                if (pv.canAfford)
                {
                    BuildSystem::placePiece(pv, *ctx.scene, *ctx.assets, inv, ctx.audio);
                    addCameraTrauma(0.10f);
                    if (ctx.postBanner) ctx.postBanner("Constructed " + pv.pieceName + " (-" + std::to_string(pv.resourceCost) + " " + pv.resourceName + ")");
                }
                else if (ctx.postBanner)
                {
                    ctx.postBanner("Need " + std::to_string(pv.resourceCost) + " " + pv.resourceName + "! Equip [1] Pickaxe to harvest.");
                }
            }
        }
        else if (!ctx.inputCapturedByUi)
        {
            // Multi-Genre Weapon Fire Dispatch (Pickaxe / Assault Rifle / Shotgun / Recurve Bow)
            if (wpn && wpn->activeWeapon == ecs::WeaponKind::AssaultRifle)
            {
                if (ctx.input->isMouseDown(MouseButton::Left) && wpn->fireCooldown <= 0.0f)
                {
                    if (wpn->rifleAmmo > 0)
                    {
                        --wpn->rifleAmmo;
                        wpn->fireCooldown = 0.11f;
                        wpn->muzzleFlashTimer = 0.06f;
                        addCameraTrauma(0.11f);
                        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::ProjectileFire, tr->position, 0.58f, 34.0f, 1.55f);
                        fireHitscanWeapon(ctx, 1, 0.014f, 22.0f, 75.0f, { 1.0f, 0.82f, 0.24f, 1.0f });
                    }
                    else if (ctx.input->isMousePressed(MouseButton::Left) && ctx.postBanner)
                    {
                        ctx.postBanner("Assault Rifle Empty! Switch Weapons [1/3/4]");
                    }
                }
            }
            else if (wpn && wpn->activeWeapon == ecs::WeaponKind::Shotgun)
            {
                if (ctx.input->isMousePressed(MouseButton::Left) && wpn->fireCooldown <= 0.0f)
                {
                    if (wpn->shotgunAmmo > 0)
                    {
                        --wpn->shotgunAmmo;
                        wpn->fireCooldown = 0.65f;
                        wpn->muzzleFlashTimer = 0.09f;
                        addCameraTrauma(0.32f);
                        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::CollisionHeavy, tr->position, 0.82f, 38.0f, 1.25f);
                        fireHitscanWeapon(ctx, 8, 0.085f, 14.0f, 28.0f, { 1.0f, 0.54f, 0.16f, 1.0f });
                    }
                    else if (ctx.postBanner)
                    {
                        ctx.postBanner("Shotgun Empty! Switch Weapons [1/2/4]");
                    }
                }
            }
            else if (wpn && wpn->activeWeapon == ecs::WeaponKind::Pickaxe)
            {
                if (ctx.input->isMousePressed(MouseButton::Left) && wpn->fireCooldown <= 0.0f && ctx.scene)
                {
                    wpn->fireCooldown = 0.42f;
                    addCameraTrauma(0.18f);
                    if (auto* anim = ctx.scene->registry().tryGet<ecs::AnimatorComponent>(m_entity))
                    {
                        anim->stateMachine.attackTimer = 0.44f;
                        anim->playClip("Attack", 0.06f);
                    }
                    const Vec3 swingFwd{ std::sin(m_facingYaw), 0.0f, std::cos(m_facingYaw) };
                    const Vec3 hitCenter = tr->position + Vec3{ 0.0f, 1.15f, 0.0f } + swingFwd * 1.55f;
                    if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::SwordSlash, hitCenter, 0.62f, 24.0f, 0.92f);

                    const auto hits = PhysicsWorld::overlapSphere(*ctx.scene, hitCenter, 2.3f, m_entity);
                    for (const auto target : hits)
                    {
                        if (auto* dest = ctx.scene->registry().tryGet<ecs::DestructibleComponent>(target); dest && !dest->shattered && ctx.assets)
                        {
                            if (inv && !dest->harvestResource.empty()) inv->addItem(dest->harvestResource, 2);
                            if (dest->applyDamage(42.0f))
                            {
                                ctx.scene->shatterDestructible(target, swingFwd, *ctx.assets, &ctx);
                            }
                            else
                            {
                                EmberVFXSystem::triggerWorldBurst(*ctx.scene, hitCenter, EmberPreset::ArcaneSparks, 12);
                                if (ctx.postBanner) ctx.postBanner("Harvested +2 " + dest->harvestResource + " (Prop HP: " + std::to_string(static_cast<i32>(dest->hp)) + ")");
                            }
                            break;
                        }
                        if (auto* cs = ctx.scene->registry().tryGet<ecs::CombatStatsComponent>(target); cs && cs->isHostile)
                        {
                            cs->applyDamage(28.0f);
                            if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::EnemyHit, hitCenter, 0.75f, 26.0f, 1.0f);
                        }
                    }
                }
            }
            else if ((m_aiming && ctx.input->isMousePressed(MouseButton::Left)) || ctx.input->isKeyPressed('G'))
            {
                onPrimaryAction(ctx);
            }

            // G key always launches kinetic orb if not handled above
            if (wpn && wpn->activeWeapon != ecs::WeaponKind::RecurveBow && ctx.input->isKeyPressed('G'))
            {
                onPrimaryAction(ctx);
            }
        }

        // Scan nearest Interactable / Objective / Grapple / Vaultable so Play HUD shows floating prompt!
        m_activeInteractPrompt.clear();
        if (ctx.scene)
        {
            f32 bestDistSq = 1e9f;
            ctx.scene->registry().each<ecs::TransformComponent, ecs::InteractableComponent>(
                [&](ecs::EntityId e, const auto& itr, const auto& ic) {
                    const auto* tag = ctx.scene->registry().tryGet<ecs::TagComponent>(e);
                    if ((tag && !tag->active) || (ic.used && !ic.repeatable)) return;
                    const f32 dSq = (itr.worldPosition - tr->position).lengthSq();
                    if (dSq <= ic.interactRadius * ic.interactRadius && dSq < bestDistSq)
                    {
                        bestDistSq = dSq;
                        m_activeInteractPrompt = ic.promptText;
                    }
                });
            ctx.scene->registry().each<ecs::TransformComponent, ecs::ObjectiveComponent>(
                [&](ecs::EntityId e, const auto& otr, const auto& obj) {
                    if (obj.completed) return;
                    const auto* tag = ctx.scene->registry().tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) return;
                    const f32 dSq = (otr.worldPosition - tr->position).lengthSq();
                    if (dSq <= obj.interactRadius * obj.interactRadius && dSq < bestDistSq)
                    {
                        bestDistSq = dSq;
                        m_activeInteractPrompt = "[Hold E] Repair " + obj.title + " (" + std::to_string(static_cast<i32>(obj.progress * 100.0f)) + "%)";
                    }
                });
            ctx.scene->registry().each<ecs::TransformComponent, ecs::VaultableComponent>(
                [&](ecs::EntityId e, const auto& vtr, const auto& vc) {
                    const auto* tag = ctx.scene->registry().tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) return;
                    const f32 dSq = (vtr.worldPosition - tr->position).lengthSq();
                    if (dSq <= vc.interactRadius * vc.interactRadius && dSq < bestDistSq)
                    {
                        bestDistSq = dSq;
                        m_activeInteractPrompt = (vc.isBarricade && !vc.dropped) ? "[E] Drop Timber Barricade" : vc.promptText;
                    }
                });
            if (m_activeInteractPrompt.empty())
            {
                ctx.scene->registry().each<ecs::TransformComponent, ecs::ClimbableSurfaceComponent>(
                    [&](ecs::EntityId e, const auto& ctr, const auto& csc) {
                        if (!csc.enabled) return;
                        const auto* tag = ctx.scene->registry().tryGet<ecs::TagComponent>(e);
                        if (tag && !tag->active) return;
                        const Vec3 d = tr->position - ctr.worldPosition;
                        if (std::abs(d.x) <= csc.halfExtents.x + 1.3f &&
                            std::abs(d.y) <= csc.halfExtents.y + 1.5f &&
                            std::abs(d.z) <= csc.halfExtents.z + 1.5f)
                        {
                            m_activeInteractPrompt = csc.promptText;
                        }
                    });
            }
            if (m_activeInteractPrompt.empty())
            {
                ctx.scene->registry().each<ecs::TransformComponent, ecs::GrappleAnchorComponent>(
                    [&](ecs::EntityId e, const auto& atr, const auto& ga) {
                        if (!ga.enabled) return;
                        const auto* tag = ctx.scene->registry().tryGet<ecs::TagComponent>(e);
                        if (tag && !tag->active) return;
                        const f32 dSq = (atr.worldPosition - tr->position).lengthSq();
                        if (dSq <= ga.maxRange * ga.maxRange && dSq >= 4.0f && dSq < bestDistSq)
                        {
                            bestDistSq = dSq;
                            m_activeInteractPrompt = ga.promptText;
                        }
                    });
            }
        }

        // Drive Skeletal Animation State Machine + Procedural Upper-Body Aim-Offset!
        if (auto* anim = ctx.scene->registry().tryGet<ecs::AnimatorComponent>(m_entity))
        {
            anim->stateMachine.moveSpeed  = m_planarSpeed;
            anim->stateMachine.isGrounded = m_grounded;
            anim->aimPitchOffset          = m_camPitch * (m_aiming ? 0.90f : 0.42f);
            if (m_dodgeTimer > 0.0f) anim->stateMachine.isDashing = true;
            const std::string targetClip  = anim->stateMachine.evaluateTargetClip(dt);
            anim->playClip(targetClip, targetClip == "Attack" || targetClip == "Dash" ? 0.08f : 0.16f);
        }
    }

    RenderCameraData Avatar::computeCameraData(const Scene& scene, Extent2u viewport, const AssetManager* assets) const
    {
        RenderCameraData cam{};
        const auto* tr = scene.registry().tryGet<ecs::TransformComponent>(m_entity);
        if (!tr) return cam;

        const Vec3 dir = lookDirection();
        const Vec3 right = Vec3::cross(Vec3::unitY(), dir).normalized();
        const Vec3 up    = Vec3::cross(dir, right).normalized();

        const f32 effHeight = cameraHeight - 0.55f * m_crouchBlend - 0.18f * m_aimBlend;
        const Vec3 pivot = tr->worldPosition + Vec3{ 0.0f, effHeight, 0.0f } + right * (0.72f * m_aimBlend);

        if (firstPerson)
        {
            cam.position = pivot + dir * 0.22f;
            cam.forward  = dir;
        }
        else
        {
            const f32 desiredDist = cameraDistance + (2.75f - cameraDistance) * m_aimBlend;
            f32 safeDist = desiredDist;

            // Spring-Arm 3rd-Person Camera Collision Avoidance (glides smoothly in front of walls & arches!)
            if (assets)
            {
                const auto hit = PhysicsWorld::sphereCast(scene, *assets, pivot, -dir, 0.26f, desiredDist, m_entity);
                if (hit.hit)
                {
                    safeDist = (std::max)(0.85f, hit.distance - 0.18f);
                }
            }

            cam.position = pivot - dir * safeDist;
            const f32 minY = scene.sampleGroundHeight(cam.position.x, cam.position.z) + 0.55f;
            if (cam.position.y < minY) cam.position.y = minY;
            cam.forward = (pivot - cam.position).normalized();
        }

        // Cinematic Camera Shake / Trauma (quadratic trauma decay)
        if (m_cameraTrauma > 0.005f)
        {
            const f32 shake = m_cameraTrauma * m_cameraTrauma;
            const f32 sx = std::sin(m_shakeClock * 43.0f) * 0.14f * shake;
            const f32 sy = std::cos(m_shakeClock * 37.0f) * 0.12f * shake;
            cam.position += right * sx + up * sy;
            cam.forward   = (cam.forward + right * (sx * 0.18f) + up * (sy * 0.18f)).normalized();
        }

        const f32 fovDeg = 62.0f + (42.0f - 62.0f) * m_aimBlend;
        cam.view = Mat4::lookAtLH(cam.position, cam.position + cam.forward, Vec3::unitY());
        cam.proj = Mat4::perspectiveLH(fovDeg * kDegToRad, viewport.aspect(), 0.1f, 500.0f);
        return cam;
    }

    // =========================================================================
    // RealmDirectives (Match / World Rules)
    // =========================================================================
    void RealmDirective::onRealmBegin(GameplayContext& /*ctx*/)
    {
        m_hud = RealmHudState{};
        m_hud.directiveTitle = className();
        m_hud.targetScore    = targetScore;
        m_hud.timeRemaining  = timeLimitSeconds;
        m_hud.showTimer      = (timeLimitSeconds > 0.0f);
        m_hud.showScore      = (targetScore > 0);
    }

    void RealmDirective::onRealmTick(GameplayContext& /*ctx*/, f32 dt)
    {
        if (m_hud.bannerTimer > 0.0f) m_hud.bannerTimer = (std::max)(0.0f, m_hud.bannerTimer - dt);
        if (m_hud.showTimer && !m_hud.completed && m_hud.timeRemaining > 0.0f)
        {
            m_hud.timeRemaining = (std::max)(0.0f, m_hud.timeRemaining - dt);
            if (m_hud.timeRemaining <= 0.0f)
            {
                m_hud.completed = true;
                postBanner("Time Expired! Press Stop to Reset.", 6.0f);
            }
        }
    }

    void RealmDirective::onScoreAdded(GameplayContext& ctx, i32 delta)
    {
        m_hud.score += delta;
        if (m_hud.showScore && !m_hud.completed && m_hud.score >= m_hud.targetScore)
        {
            m_hud.completed = true;
            postBanner("DIRECTIVE COMPLETE! Victory Achieved!", 6.0f);
            if (ctx.audio) ctx.audio->playEffect(SoundEffect::JumpImpulse, 0.8f, 1.35f);
        }
    }

    bool RealmDirective::onDrawGameHud(Engine& /*engine*/, ui::AcheronUI& /*ui*/, ui::Rect /*viewport*/)
    {
        return false;
    }

    void RealmDirective::postBanner(const std::string& text, f32 duration)
    {
        m_hud.bannerText  = text;
        m_hud.bannerTimer = duration;
    }

    void FreeRoamDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Free Roam Sandbox";
        m_hud.objectiveText  = "WASD: Move | Shift: Sprint | Space: Jump | C: Crouch | RMB: Look | V: 1st/3rd Cam";
        postBanner("Play Mode Active", 2.6f);
    }

    void ArenaTrialDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Arena Relic Trial";
        m_hud.objectiveText  = "Collect glowing Relic Orbs around the arena before time runs out!";
        postBanner("ARENA TRIAL STARTED — Collect All Relics!", 3.5f);
    }

    void ArenaTrialDirective::onRealmTick(GameplayContext& ctx, f32 dt)
    {
        RealmDirective::onRealmTick(ctx, dt);
    }

    void DemolitionDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Physics Sandbox";
        m_hud.objectiveText  = "RMB+WASD: Fly | Press G to Fire Heavy Kinetic Spheres!";
        postBanner("PHYSICS SANDBOX LIVE", 2.8f);
    }

    // =========================================================================
    // ClassForge — Generates real C++23 derived class .h and .cpp files!
    // =========================================================================
    Result<std::pair<std::string, std::string>> ClassForge::generateClassFiles(
        const std::string& outputDir,
        const std::string& className,
        const std::string& baseClassName,
        ClassCategory category,
        const std::vector<ForgePropertySpec>& props)
    {
        if (className.empty() || !std::isalpha(static_cast<unsigned char>(className[0])))
        {
            return std::unexpected("Class name must start with an alphabetic character.");
        }
        for (char c : className)
        {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
                return std::unexpected("Class name may only contain letters, digits, and underscores.");
        }

        namespace fs = std::filesystem;
        std::error_code ec;
        fs::create_directories(outputDir, ec);

        const std::string catStr = (category == ClassCategory::Avatar) ? "Avatar"
                                 : (category == ClassCategory::RealmDirective) ? "RealmDirective"
                                 : "Vessel";

        const fs::path hPath   = fs::path(outputDir) / (className + ".h");
        const fs::path cppPath = fs::path(outputDir) / (className + ".cpp");

        auto cppType = [](PropertyType t) -> const char* {
            switch (t)
            {
                case PropertyType::Bool:   return "bool";
                case PropertyType::Int:    return "acheron::i32";
                case PropertyType::Float:  return "acheron::f32";
                case PropertyType::Vec3:   return "acheron::Vec3";
                case PropertyType::Color3: return "acheron::Vec3";
                case PropertyType::String: return "std::string";
            }
            return "acheron::f32";
        };

        std::ostringstream h;
        h << "#pragma once\n\n"
          << "#include <Acheron/Gameplay/GameplayFramework.h>\n\n"
          << "namespace game\n{\n"
          << "    class " << className << " : public acheron::" << baseClassName << "\n"
          << "    {\n"
          << "        ACH_CLASS(" << className << ", " << baseClassName << ", " << catStr << ")\n"
          << "    public:\n"
          << "        static void reflectProperties(acheron::TypeBuilder<" << className << ">& b)\n"
          << "        {\n"
          << "            b.desc(\"User-created " << baseClassName << " class forged inside Acheron Studio.\")";
        for (const auto& p : props)
        {
            if (p.name.empty()) continue;
            const std::string disp = p.displayName.empty() ? p.name : p.displayName;
            if (p.type == PropertyType::Color3)
                h << "\n             .propColor(\"" << p.name << "\", \"" << disp << "\", &" << className << "::" << p.name << ")";
            else
                h << "\n             .prop(\"" << p.name << "\", \"" << disp << "\", &" << className << "::" << p.name << ")";
        }
        h << ";\n        }\n\n";

        if (category == ClassCategory::RealmDirective)
        {
            h << "        void onRealmBegin(acheron::GameplayContext& ctx) override;\n"
              << "        void onRealmTick(acheron::GameplayContext& ctx, acheron::f32 dt) override;\n\n";
        }
        else
        {
            h << "        void onSpawn(acheron::GameplayContext& ctx) override;\n"
              << "        void onTick(acheron::GameplayContext& ctx, acheron::f32 dt) override;\n\n";
        }

        for (const auto& p : props)
        {
            if (p.name.empty()) continue;
            h << "        " << cppType(p.type) << " " << p.name << "{ " << p.defaultValue << " };\n";
        }
        h << "    };\n}\n";

        std::ostringstream cpp;
        cpp << "#include \"" << className << ".h\"\n"
            << "#include <Acheron/Core/Logger.h>\n"
            << "#include <Acheron/ECS/Components.h>\n"
            << "#include <Acheron/Scene/Scene.h>\n\n"
            << "namespace game\n{\n"
            << "    ACH_REGISTER_CLASS(" << className << ", " << baseClassName << ", " << catStr << ")\n\n";

        if (category == ClassCategory::RealmDirective)
        {
            cpp << "    void " << className << "::onRealmBegin(acheron::GameplayContext& ctx)\n"
                << "    {\n"
                << "        acheron::" << baseClassName << "::onRealmBegin(ctx);\n"
                << "        m_hud.directiveTitle = \"" << className << "\";\n"
                << "        postBanner(\"" << className << " Active!\", 3.0f);\n"
                << "    }\n\n"
                << "    void " << className << "::onRealmTick(acheron::GameplayContext& ctx, acheron::f32 dt)\n"
                << "    {\n"
                << "        acheron::" << baseClassName << "::onRealmTick(ctx, dt);\n"
                << "    }\n";
        }
        else
        {
            cpp << "    void " << className << "::onSpawn(acheron::GameplayContext& ctx)\n"
                << "    {\n"
                << "        acheron::" << baseClassName << "::onSpawn(ctx);\n"
                << "        ACH_LOG_INFO(\"Game\", \"" << className << " spawned on entity {}\", entity().index);\n"
                << "    }\n\n"
                << "    void " << className << "::onTick(acheron::GameplayContext& ctx, acheron::f32 dt)\n"
                << "    {\n"
                << "        acheron::" << baseClassName << "::onTick(ctx, dt);\n"
                << "        // Add custom per-frame gameplay behavior here\n"
                << "    }\n";
        }
        cpp << "}\n";

        {
            std::ofstream hf(hPath, std::ios::trunc);
            if (!hf.is_open()) return std::unexpected("Cannot write header: " + hPath.string());
            hf << h.str();
        }
        {
            std::ofstream cf(cppPath, std::ios::trunc);
            if (!cf.is_open()) return std::unexpected("Cannot write source: " + cppPath.string());
            cf << cpp.str();
        }

        ACH_LOG_INFO("ClassForge", "Forged C++ class '{}' -> {} & {}", className, hPath.string(), cppPath.string());
        return std::make_pair(hPath.string(), cppPath.string());
    }
}
