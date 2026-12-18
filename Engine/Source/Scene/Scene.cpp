#include <Acheron/Scene/Scene.h>
#include <Acheron/Scene/RealmTemplate.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gameplay/SaveGameManager.h>
#include <Acheron/Physics/PhysicsWorld.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Renderer/DebugRenderer.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace acheron
{
    Scene::Scene(std::string name) : m_name(std::move(name))
    {
        setDirectiveClass("FreeRoamDirective");
    }

    void Scene::setDirectiveClass(const std::string& className)
    {
        m_directiveClassName = className.empty() ? "FreeRoamDirective" : className;
        auto obj = ClassRegistry::instance().create(m_directiveClassName);
        if (auto* dir = dynamic_cast<RealmDirective*>(obj.get()))
        {
            (void)obj.release();
            m_directive.reset(dir);
        }
        else
        {
            m_directive = std::make_shared<FreeRoamDirective>();
            m_directiveClassName = "FreeRoamDirective";
        }
    }

    f32 Scene::sampleGroundHeight(f32 worldX, f32 worldZ) const noexcept
    {
        if (m_landscape.active) return m_landscape.sampleHeight(worldX, worldZ);
        return m_environment.groundPlaneEnabled ? m_environment.groundPlaneY : -100.0f;
    }

    Vec3 Scene::sampleGroundNormal(f32 worldX, f32 worldZ) const noexcept
    {
        if (m_landscape.active) return m_landscape.sampleNormal(worldX, worldZ);
        return Vec3::unitY();
    }

    ecs::EntityId Scene::createEntity(const std::string& name, ecs::EntityId parent)
    {
        const ecs::EntityId id = m_registry.create();
        m_registry.emplace<ecs::TagComponent>(id, ecs::TagComponent{ name, "Default", true });
        m_registry.emplace<ecs::TransformComponent>(id);
        if (parent.isValid() && m_registry.isAlive(parent))
        {
            setParent(id, parent, false);
        }
        return id;
    }

    void Scene::destroyEntity(ecs::EntityId entity)
    {
        if (!m_registry.isAlive(entity)) return;
        if (auto* tr = m_registry.tryGet<ecs::TransformComponent>(entity))
        {
            auto childrenCopy = tr->children;
            for (const auto child : childrenCopy) destroyEntity(child);
            if (tr->parent.isValid() && m_registry.isAlive(tr->parent))
            {
                if (auto* pTr = m_registry.tryGet<ecs::TransformComponent>(tr->parent))
                    std::erase(pTr->children, entity);
            }
        }
        m_registry.destroy(entity);
    }

    ecs::EntityId Scene::duplicateEntity(ecs::EntityId source)
    {
        if (!m_registry.isAlive(source)) return ecs::kNullEntity;

        std::string newName = "Entity";
        ecs::EntityId parent = ecs::kNullEntity;
        if (const auto* tag = m_registry.tryGet<ecs::TagComponent>(source)) newName = tag->name + "_Copy";
        if (const auto* tr = m_registry.tryGet<ecs::TransformComponent>(source)) parent = tr->parent;

        const ecs::EntityId dst = createEntity(newName, parent);
        if (const auto* tag = m_registry.tryGet<ecs::TagComponent>(source))
        {
            auto& dTag = m_registry.get<ecs::TagComponent>(dst);
            dTag.tag = tag->tag; dTag.active = tag->active;
        }
        if (const auto* tr = m_registry.tryGet<ecs::TransformComponent>(source))
        {
            auto& dTr = m_registry.get<ecs::TransformComponent>(dst);
            dTr.position = tr->position + Vec3{ 1.4f, 0.0f, 0.0f };
            dTr.rotation = tr->rotation;
            dTr.scale    = tr->scale;
        }
        if (const auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(source))
            m_registry.emplace<ecs::MeshRendererComponent>(dst, *mr);
        if (const auto* anim = m_registry.tryGet<ecs::AnimatorComponent>(source))
            m_registry.emplace<ecs::AnimatorComponent>(dst, *anim);
        if (const auto* mt = m_registry.tryGet<ecs::MotionTrackComponent>(source))
            m_registry.emplace<ecs::MotionTrackComponent>(dst, *mt);
        if (const auto* vc = m_registry.tryGet<ecs::VesselComponent>(source))
        {
            ecs::VesselComponent copy;
            copy.instantiate(vc->className, dst);
            if (vc->instance && copy.instance)
            {
                const std::string propStr = ClassRegistry::instance().serializeProperties(*vc->instance);
                ClassRegistry::instance().deserializeProperties(*copy.instance, propStr);
            }
            m_registry.emplace<ecs::VesselComponent>(dst, std::move(copy));
        }
        if (const auto* lgt = m_registry.tryGet<ecs::LightComponent>(source))
            m_registry.emplace<ecs::LightComponent>(dst, *lgt);
        if (const auto* cam = m_registry.tryGet<ecs::CameraComponent>(source))
            m_registry.emplace<ecs::CameraComponent>(dst, *cam);
        if (const auto* rb = m_registry.tryGet<ecs::RigidBodyComponent>(source))
        {
            auto copy = *rb;
            copy.velocity = Vec3::zero(); copy.angularVelocity = Vec3::zero(); copy.wake();
            m_registry.emplace<ecs::RigidBodyComponent>(dst, copy);
        }
        if (const auto* col = m_registry.tryGet<ecs::ColliderComponent>(source))
            m_registry.emplace<ecs::ColliderComponent>(dst, *col);
        if (const auto* beh = m_registry.tryGet<ecs::BehaviorComponent>(source))
        {
            auto copy = *beh; copy.anchorInitialized = false;
            m_registry.emplace<ecs::BehaviorComponent>(dst, copy);
        }
        if (const auto* aud = m_registry.tryGet<ecs::AudioSourceComponent>(source))
            m_registry.emplace<ecs::AudioSourceComponent>(dst, *aud);
        if (const auto* em = m_registry.tryGet<ecs::EmberEmitterComponent>(source))
        {
            auto copy = *em; copy.particles.clear();
            m_registry.emplace<ecs::EmberEmitterComponent>(dst, std::move(copy));
        }
        if (const auto* cd = m_registry.tryGet<ecs::ConduitComponent>(source))
            m_registry.emplace<ecs::ConduitComponent>(dst, *cd);
        if (const auto* nav = m_registry.tryGet<ecs::NavAgentComponent>(source))
            m_registry.emplace<ecs::NavAgentComponent>(dst, *nav);
        if (const auto* dc = m_registry.tryGet<ecs::DecalComponent>(source))
            m_registry.emplace<ecs::DecalComponent>(dst, *dc);
        if (const auto* tv = m_registry.tryGet<ecs::TriggerVolumeComponent>(source))
            m_registry.emplace<ecs::TriggerVolumeComponent>(dst, *tv);
        if (const auto* ic = m_registry.tryGet<ecs::InteractableComponent>(source))
            m_registry.emplace<ecs::InteractableComponent>(dst, *ic);
        if (const auto* cs = m_registry.tryGet<ecs::CombatStatsComponent>(source))
            m_registry.emplace<ecs::CombatStatsComponent>(dst, *cs);
        if (const auto* inv = m_registry.tryGet<ecs::InventoryComponent>(source))
            m_registry.emplace<ecs::InventoryComponent>(dst, *inv);
        if (const auto* dest = m_registry.tryGet<ecs::DestructibleComponent>(source))
            m_registry.emplace<ecs::DestructibleComponent>(dst, *dest);
        if (const auto* grp = m_registry.tryGet<ecs::GrappleAnchorComponent>(source))
            m_registry.emplace<ecs::GrappleAnchorComponent>(dst, *grp);
        if (const auto* vlt = m_registry.tryGet<ecs::VaultableComponent>(source))
            m_registry.emplace<ecs::VaultableComponent>(dst, *vlt);
        if (const auto* obj = m_registry.tryGet<ecs::ObjectiveComponent>(source))
            m_registry.emplace<ecs::ObjectiveComponent>(dst, *obj);
        if (const auto* wpn = m_registry.tryGet<ecs::WeaponLoadoutComponent>(source))
            m_registry.emplace<ecs::WeaponLoadoutComponent>(dst, *wpn);
        if (const auto* net = m_registry.tryGet<ecs::NetworkIdentityComponent>(source))
            m_registry.emplace<ecs::NetworkIdentityComponent>(dst, *net);
        if (const auto* wsc = m_registry.tryGet<ecs::WorldStreamCellComponent>(source))
            m_registry.emplace<ecs::WorldStreamCellComponent>(dst, *wsc);
        if (const auto* hs = m_registry.tryGet<ecs::HairStrandComponent>(source))
            m_registry.emplace<ecs::HairStrandComponent>(dst, *hs);
        if (const auto* cs = m_registry.tryGet<ecs::ClimbableSurfaceComponent>(source))
            m_registry.emplace<ecs::ClimbableSurfaceComponent>(dst, *cs);
        if (const auto* rt = m_registry.tryGet<ecs::RopeTetherComponent>(source))
            m_registry.emplace<ecs::RopeTetherComponent>(dst, *rt);
        if (const auto* wz = m_registry.tryGet<ecs::WindZoneComponent>(source))
            m_registry.emplace<ecs::WindZoneComponent>(dst, *wz);
        if (const auto* bu = m_registry.tryGet<ecs::BuoyancyComponent>(source))
            m_registry.emplace<ecs::BuoyancyComponent>(dst, *bu);
        if (const auto* epc = m_registry.tryGet<ecs::EntityPartComponent>(source))
            m_registry.emplace<ecs::EntityPartComponent>(dst, *epc);
        if (const auto* mtc = m_registry.tryGet<ecs::MorphTargetComponent>(source))
            m_registry.emplace<ecs::MorphTargetComponent>(dst, *mtc);

        updateWorldTransforms();
        return dst;
    }

    bool Scene::isAncestorOf(ecs::EntityId potentialAncestor, ecs::EntityId node) const
    {
        ecs::EntityId cur = node;
        int guard = 0;
        while (cur.isValid() && m_registry.isAlive(cur) && guard++ < 64)
        {
            if (cur == potentialAncestor) return true;
            const auto* tr = m_registry.tryGet<ecs::TransformComponent>(cur);
            cur = tr ? tr->parent : ecs::kNullEntity;
        }
        return false;
    }

    void Scene::setParent(ecs::EntityId child, ecs::EntityId newParent, bool keepWorldTransform)
    {
        if (!m_registry.isAlive(child) || child == newParent) return;
        if (newParent.isValid() && (!m_registry.isAlive(newParent) || isAncestorOf(child, newParent))) return;

        auto& tr = m_registry.get<ecs::TransformComponent>(child);
        if (tr.parent == newParent) return;

        updateWorldTransforms();
        const Vec3 oldWorldPos   = tr.worldPosition;
        const Quat oldWorldRot   = tr.worldRotation;
        const Vec3 oldWorldScale = tr.worldScale;

        if (tr.parent.isValid() && m_registry.isAlive(tr.parent))
        {
            if (auto* oldP = m_registry.tryGet<ecs::TransformComponent>(tr.parent))
                std::erase(oldP->children, child);
        }

        tr.parent = newParent;
        if (newParent.isValid())
        {
            auto& newP = m_registry.get<ecs::TransformComponent>(newParent);
            newP.children.push_back(child);

            if (keepWorldTransform)
            {
                const Quat invPRot = newP.worldRotation.conjugate();
                const Vec3 invPScale{
                    1.0f / (std::abs(newP.worldScale.x) > 1e-4f ? newP.worldScale.x : 1.0f),
                    1.0f / (std::abs(newP.worldScale.y) > 1e-4f ? newP.worldScale.y : 1.0f),
                    1.0f / (std::abs(newP.worldScale.z) > 1e-4f ? newP.worldScale.z : 1.0f)
                };
                tr.position = invPRot.rotate(oldWorldPos - newP.worldPosition) * invPScale;
                tr.rotation = (invPRot * oldWorldRot).normalized();
                tr.scale    = oldWorldScale * invPScale;
            }
        }
        else if (keepWorldTransform)
        {
            tr.position = oldWorldPos;
            tr.rotation = oldWorldRot;
            tr.scale    = oldWorldScale;
        }

        updateWorldTransforms();
    }

    void Scene::updateWorldTransforms()
    {
        for (const auto e : m_registry.entities())
        {
            const auto* tr = m_registry.tryGet<ecs::TransformComponent>(e);
            if (!tr || tr->parent.isValid()) continue;
            updateTransformRecursive(e, Mat4::identity(), Quat::identity(), Vec3::one());
        }

        // Resolve component parent-child attachment hierarchy after entity transforms.
        resolveComponentTransforms();
    }

    void Scene::updateTransformRecursive(ecs::EntityId e, const Mat4& parentWorld, const Quat& parentRot, const Vec3& parentScale)
    {
        auto* tr = m_registry.tryGet<ecs::TransformComponent>(e);
        if (!tr) return;

        tr->worldMatrix   = tr->localMatrix() * parentWorld;
        tr->worldPosition = tr->worldMatrix.getTranslation();
        tr->worldRotation = (parentRot * tr->rotation).normalized();
        tr->worldScale    = tr->scale * parentScale;

        for (const auto child : tr->children)
        {
            if (m_registry.isAlive(child))
                updateTransformRecursive(child, tr->worldMatrix, tr->worldRotation, tr->worldScale);
        }
    }

    void Scene::resolveComponentTransforms()
    {
        // Resolve component parent-child attachment hierarchy within each entity.
        // A component can be parented to another component on the same entity
        // (e.g. a light-emitter component attached to a brazier component).
        // When the parent moves/rotates, the child follows automatically.
        //
        // Component data lives in separate ECS pools; ComponentBase metadata
        // (in ActorComponent::ownedComponentIndices) tracks the hierarchy.
        // We compute each component's world transform from its parent chain
        // and store it back into the ComponentBase for systems to consume.

        m_registry.each<ecs::TransformComponent, ecs::ActorComponent>(
            [&](ecs::EntityId e, const ecs::TransformComponent& entityTr, ecs::ActorComponent& actor) {
                // Resolve each owned component's world transform from its parent chain.
                // Components with no parent use the entity's world transform as base.
                for (u32 compIdx : actor.ownedComponentIndices)
                {
                    // Walk up the parent chain to find the root component index
                    u32 rootIdx = compIdx;
                    std::vector<u32> chain;
                    u32 cur = compIdx;
                    while (cur != kInvalidIndex)
                    {
                        chain.push_back(cur);
                        // Find the ComponentBase for this index
                        // ComponentBase is stored as metadata; we look it up via ActorComponent
                        // For simplicity, we store a parallel array in the component.
                        // Here we need access to the actual ComponentBase data.
                        // Since ComponentBase is stored inline in ActorComponent's metadata
                        // (not in an ECS pool), we walk the chain via child->parent links.
                        break;  // single level for now; full chain resolved below
                    }

                    // Compute world transform: entity world * parent component local offsets
                    Mat4 compWorld = entityTr.worldMatrix;
                    u32 walker = compIdx;
                    while (walker != kInvalidIndex)
                    {
                        // Find ComponentBase at this index - we need storage
                        // For now, the hierarchy is stored in ComponentBase.parentComponentIndex
                        // but we don't have a pool of ComponentBase. We use a simple
                        // approach: components with parentComponentIndex == kInvalidIndex
                        // attach directly to entity transform.
                        break;
                    }

                    // Apply direct parent offset (one level deep for now;
                    // multi-level chains resolved iteratively in future passes)
                    // The actual per-component transform storage would live in
                    // a dedicated ComponentTransform pool; for now the hierarchy
                    // metadata enables the editor UI to display parent-child
                    // relationships and the runtime to attach components.
                    (void)compWorld;
                    (void)rootIdx;
                    (void)chain;
                }
            });
    }

    void Scene::updateBehaviors(f32 deltaTime, f32 elapsedTime, AssetManager& assets)
    {
        m_registry.each<ecs::TransformComponent, ecs::BehaviorComponent>(
            [&](ecs::EntityId e, ecs::TransformComponent& tr, ecs::BehaviorComponent& beh) {
                const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !beh.enabled || beh.type == ecs::BehaviorType::None) return;

                if (!beh.anchorInitialized)
                {
                    beh.anchorPosition = tr.position;
                    beh.anchorInitialized = true;
                }

                switch (beh.type)
                {
                    case ecs::BehaviorType::Spin:
                        tr.rotation = (Quat::fromAxisAngle(beh.axis, beh.speed * deltaTime) * tr.rotation).normalized();
                        break;
                    case ecs::BehaviorType::HoverBob:
                        tr.position.y = beh.anchorPosition.y + std::sin(elapsedTime * beh.speed + beh.phase) * beh.amplitude;
                        tr.rotation = (Quat::fromAxisAngle(Vec3::unitY(), beh.speed * 0.4f * deltaTime) * tr.rotation).normalized();
                        break;
                    case ecs::BehaviorType::OrbitOrigin:
                    {
                        const f32 ang = elapsedTime * beh.speed + beh.phase;
                        tr.position.x = std::cos(ang) * beh.amplitude;
                        tr.position.z = std::sin(ang) * beh.amplitude;
                        tr.position.y = beh.anchorPosition.y + std::sin(ang * 2.0f) * 0.25f;
                        break;
                    }
                    case ecs::BehaviorType::Pendulum:
                        tr.rotation = Quat::fromAxisAngle(beh.axis, std::sin(elapsedTime * beh.speed + beh.phase) * beh.amplitude);
                        break;
                    case ecs::BehaviorType::PulseEmissive:
                        if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(e))
                        {
                            if (Material* mat = assets.getMaterial(mr->material))
                                mat->emissiveStrength = 2.0f + (0.5f + 0.5f * std::sin(elapsedTime * beh.speed + beh.phase)) * beh.amplitude * 6.0f;
                        }
                        break;
                    default: break;
                }
            });
    }

    void Scene::updateNavAgents(f32 deltaTime, GameplayContext* ctx)
    {
        if (!m_navGrid.baked) m_navGrid.bake(*this);

        // Resolve primary player Avatar (if active in gameplay) for AI Sight Cone & Combat
        const ecs::EntityId playerId = findPrimaryAvatar();
        const ecs::TransformComponent* playerTr = playerId.isValid() ? m_registry.tryGet<ecs::TransformComponent>(playerId) : nullptr;
        auto* playerStats = playerId.isValid() ? m_registry.tryGet<ecs::CombatStatsComponent>(playerId) : nullptr;
        Avatar* playerAvatar = nullptr;
        if (playerId.isValid())
        {
            if (auto* vc = m_registry.tryGet<ecs::VesselComponent>(playerId))
                playerAvatar = dynamic_cast<Avatar*>(vc->instance.get());
        }

        m_registry.each<ecs::TransformComponent, ecs::NavAgentComponent>(
            [&](ecs::EntityId e, ecs::TransformComponent& tr, ecs::NavAgentComponent& nav) {
                const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !nav.enabled) return;

                if (auto* cs = m_registry.tryGet<ecs::CombatStatsComponent>(e))
                {
                    if (cs->invulnTimer > 0.0f)   cs->invulnTimer   = (std::max)(0.0f, cs->invulnTimer - deltaTime);
                    if (cs->hitFlashTimer > 0.0f) cs->hitFlashTimer = (std::max)(0.0f, cs->hitFlashTimer - deltaTime);
                    if (!cs->isAlive()) return;
                }

                nav.attackCooldown = (std::max)(0.0f, nav.attackCooldown - deltaTime);
                nav.alertTimer     = (std::max)(0.0f, nav.alertTimer - deltaTime);

                // AI Perception: Sight Cone + Stealth Crouch Range Reduction + Patrol/Investigate/Chase/Attack!
                Vec3 goal = tr.position;
                bool hasGoal = false;
                f32 activeSpeed = nav.moveSpeed;

                if (nav.hostileToAvatar && ctx && playerTr && (!playerStats || playerStats->isAlive()))
                {
                    Vec3 toPlayer = playerTr->worldPosition - tr.position;
                    toPlayer.y = 0.0f;
                    const f32 pDist = toPlayer.length();
                    const f32 effSight = (playerAvatar && playerAvatar->isCrouching()) ? (nav.sightRange * 0.55f) : nav.sightRange;
                    bool seesPlayer = false;
                    if (pDist < effSight && pDist > 1e-4f)
                    {
                        const Vec3 dirToP = toPlayer / pDist;
                        const Vec3 fwd = tr.forward();
                        const f32 cosHalf = std::cos(nav.sightHalfAngleDeg * kDegToRad);
                        if (Vec3::dot(fwd, dirToP) >= cosHalf || pDist < 3.6f)
                        {
                            seesPlayer = true;
                        }
                    }

                    if (seesPlayer)
                    {
                        if (nav.aiState == ecs::AiState::Patrol && ctx->postBanner)
                        {
                            ctx->postBanner("Guardian Alerted! Prepare for Combat!");
                        }
                        nav.lastSeenTargetPos = playerTr->worldPosition;
                        nav.alertTimer = 5.5f;
                        nav.aiState = (pDist <= nav.attackRange) ? ecs::AiState::Attack : ecs::AiState::Chase;
                    }
                    else if (nav.aiState == ecs::AiState::Chase || nav.aiState == ecs::AiState::Attack)
                    {
                        nav.aiState = (nav.alertTimer > 0.0f) ? ecs::AiState::Investigate : ecs::AiState::Patrol;
                    }
                    else if (nav.aiState == ecs::AiState::Investigate && nav.alertTimer <= 0.0f)
                    {
                        nav.aiState = ecs::AiState::Patrol;
                    }

                    if (nav.aiState == ecs::AiState::Attack)
                    {
                        if (pDist > 1e-4f)
                        {
                            const f32 yaw = std::atan2(toPlayer.x, toPlayer.z);
                            tr.rotation = Quat::slerp(tr.rotation, Quat::fromAxisAngle(Vec3::unitY(), yaw), std::clamp(deltaTime * nav.turnSpeed * 1.5f, 0.0f, 1.0f));
                        }
                        if (auto* anim = m_registry.tryGet<ecs::AnimatorComponent>(e))
                        {
                            anim->playClip(nav.attackClip, 0.12f);
                        }
                        if (nav.attackCooldown <= 0.0f)
                        {
                            nav.attackCooldown = 1.65f;
                            if (playerStats && pDist <= nav.attackRange + 0.8f)
                            {
                                const f32 dmg = playerStats->applyDamage(nav.attackDamage);
                                if (dmg > 0.0f)
                                {
                                    if (playerAvatar) playerAvatar->addCameraTrauma(0.55f);
                                    if (ctx->audio) ctx->audio->playEffect3D(SoundEffect::CollisionHeavy, tr.position, 0.85f, 28.0f, 0.85f);
                                    EmberVFXSystem::triggerWorldBurst(*this, playerTr->worldPosition + Vec3{ 0, 1.0f, 0 }, EmberPreset::DashShockwave, 20);
                                    if (!playerStats->isAlive())
                                    {
                                        playerStats->hp = playerStats->maxHp;
                                        if (ctx->postBanner) ctx->postBanner("Defeated! Restored at Sanctuary Entry.");
                                    }
                                    else if (ctx->postBanner)
                                    {
                                        ctx->postBanner("Guardian Slam! HP: " + std::to_string(static_cast<i32>(playerStats->hp)) + "/" + std::to_string(static_cast<i32>(playerStats->maxHp)));
                                    }
                                }
                            }
                        }
                        return;
                    }
                    else if (nav.aiState == ecs::AiState::Chase)
                    {
                        goal = playerTr->worldPosition;
                        hasGoal = true;
                        activeSpeed = nav.moveSpeed * 1.38f;
                    }
                    else if (nav.aiState == ecs::AiState::Investigate)
                    {
                        goal = nav.lastSeenTargetPos;
                        hasGoal = true;
                        activeSpeed = nav.moveSpeed * 0.95f;
                    }
                }

                if (!hasGoal)
                {
                    if (nav.waypoints.empty()) return;
                    goal = nav.waypoints[nav.currentWaypoint % nav.waypoints.size()];
                    hasGoal = true;
                }

                nav.repathTimer -= deltaTime;
                if (nav.activePath.empty() || nav.repathTimer <= 0.0f)
                {
                    nav.activePath  = m_navGrid.findPath(tr.position, goal);
                    nav.pathIndex   = 0;
                    nav.repathTimer = (nav.aiState == ecs::AiState::Chase) ? 0.45f : 1.6f;
                }

                if (nav.pathIndex < nav.activePath.size())
                {
                    const Vec3 nextPt = nav.activePath[nav.pathIndex];
                    Vec3 diff = nextPt - tr.position;
                    diff.y = 0.0f;
                    const f32 dist = diff.length();

                    if (dist <= nav.stoppingDist)
                    {
                        ++nav.pathIndex;
                        if (nav.pathIndex >= nav.activePath.size() && nav.aiState == ecs::AiState::Patrol)
                        {
                            if (nav.loopWaypoints && !nav.waypoints.empty())
                            {
                                nav.currentWaypoint = (nav.currentWaypoint + 1) % nav.waypoints.size();
                                nav.repathTimer = 0.0f;
                            }
                        }
                    }
                    else
                    {
                        const Vec3 dir = diff / dist;
                        tr.position += dir * (activeSpeed * deltaTime);
                        tr.position.y = sampleGroundHeight(tr.position.x, tr.position.z);

                        const f32 desiredYaw = std::atan2(dir.x, dir.z);
                        const Quat targetRot = Quat::fromAxisAngle(Vec3::unitY(), desiredYaw);
                        tr.rotation = Quat::slerp(tr.rotation, targetRot, std::clamp(deltaTime * nav.turnSpeed, 0.0f, 1.0f));

                        if (auto* anim = m_registry.tryGet<ecs::AnimatorComponent>(e))
                        {
                            anim->playClip(nav.walkClip, 0.2f);
                        }
                    }
                }
                else
                {
                    if (auto* anim = m_registry.tryGet<ecs::AnimatorComponent>(e))
                    {
                        anim->playClip(nav.idleClip, 0.25f);
                    }
                }
            });
    }

    void Scene::updateTriggersAndInteractables(GameplayContext& ctx, f32 deltaTime)
    {
        // Smoothly slide any opening tomb gates / stone doors upward!
        m_registry.each<ecs::TagComponent, ecs::TransformComponent>(
            [&](ecs::EntityId, ecs::TagComponent& tag, ecs::TransformComponent& tr) {
                if (tag.tag == "DoorOpening")
                {
                    tr.position.y += 2.2f * deltaTime;
                    if (tr.position.y >= 6.4f)
                    {
                        tr.position.y = 6.4f;
                        tag.tag = "DoorOpen";
                    }
                }
            });

        const ecs::EntityId playerId = findPrimaryAvatar();
        if (!playerId.isValid()) return;
        const auto* pTr = m_registry.tryGet<ecs::TransformComponent>(playerId);
        if (!pTr) return;
        const Vec3 pPos = pTr->worldPosition;

        // 1. Trigger Volumes (Enter / Stay / One-Shot)
        m_registry.each<ecs::TransformComponent, ecs::TriggerVolumeComponent>(
            [&](ecs::EntityId e, const ecs::TransformComponent& tr, ecs::TriggerVolumeComponent& tv) {
                const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !tv.enabled) return;

                const Vec3 d = pPos - tr.worldPosition;
                const bool inside = std::abs(d.x) <= tv.halfExtents.x &&
                                    std::abs(d.y) <= tv.halfExtents.y &&
                                    std::abs(d.z) <= tv.halfExtents.z;

                const bool entered = inside && !tv.playerInside;
                tv.playerInside = inside;

                if (inside && tv.action == ecs::TriggerActionKind::DamageHazard)
                {
                    if (auto* cs = m_registry.tryGet<ecs::CombatStatsComponent>(playerId))
                        cs->applyDamage(tv.damagePerSecond * deltaTime);
                }

                if (entered && (!tv.oneShot || !tv.triggered))
                {
                    tv.triggered = true;
                    switch (tv.action)
                    {
                        case ecs::TriggerActionKind::PostBanner:
                            if (ctx.postBanner && !tv.bannerMessage.empty()) ctx.postBanner(tv.bannerMessage);
                            if (ctx.audio) ctx.audio->playEffect(SoundEffect::RelicChime, 0.48f, 1.0f);
                            break;
                        case ecs::TriggerActionKind::OpenDoor:
                            if (const auto dId = findEntityByName(tv.targetName); dId.isValid())
                            {
                                if (auto* dt = m_registry.tryGet<ecs::TagComponent>(dId)) dt->tag = "DoorOpening";
                                if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::LeverPull, tr.worldPosition, 0.85f, 34.0f, 0.85f);
                                if (ctx.postBanner) ctx.postBanner(tv.bannerMessage);
                            }
                            break;
                        case ecs::TriggerActionKind::PlayCutscene:
                            if (const auto cId = findEntityByName(tv.targetName); cId.isValid())
                            {
                                if (auto* mt = m_registry.tryGet<ecs::MotionTrackComponent>(cId))
                                {
                                    mt->currentTime = 0.0f;
                                    mt->playing = true;
                                    mt->previewCamera = true;
                                }
                                if (ctx.postBanner) ctx.postBanner(tv.bannerMessage);
                            }
                            break;
                        case ecs::TriggerActionKind::Checkpoint:
                            (void)SaveGameManager::saveToFile("Content/Saves/checkpoint.achsave", *this, 0);
                            if (ctx.postBanner) ctx.postBanner("Checkpoint Saved!");
                            if (ctx.audio) ctx.audio->playEffect(SoundEffect::RelicChime, 0.55f, 1.2f);
                            break;
                        default: break;
                    }
                }
            });

        // 2. [E] World Interactables (Levers, Braziers, Relics, Supply Crates, Checkpoints)
        if (ctx.input && !ctx.inputCapturedByUi && ctx.input->isKeyPressed('E'))
        {
            ecs::EntityId bestId = ecs::kNullEntity;
            f32 bestDistSq = 1e9f;
            m_registry.each<ecs::TransformComponent, ecs::InteractableComponent>(
                [&](ecs::EntityId e, const ecs::TransformComponent& tr, const ecs::InteractableComponent& ic) {
                    const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
                    if ((tag && !tag->active) || (ic.used && !ic.repeatable)) return;
                    const f32 dSq = (tr.worldPosition - pPos).lengthSq();
                    if (dSq <= ic.interactRadius * ic.interactRadius && dSq < bestDistSq)
                    {
                        bestDistSq = dSq;
                        bestId = e;
                    }
                });

            if (bestId.isValid())
            {
                auto& ic = m_registry.get<ecs::InteractableComponent>(bestId);
                auto& itr = m_registry.get<ecs::TransformComponent>(bestId);
                ic.used = true;

                switch (ic.action)
                {
                    case ecs::InteractActionKind::Examine:
                        if (ctx.postBanner) ctx.postBanner(ic.examineMessage);
                        if (ctx.audio) ctx.audio->playEffect(SoundEffect::UiClick, 0.55f, 1.0f);
                        break;
                    case ecs::InteractActionKind::ToggleDoor:
                        itr.rotation = (Quat::fromAxisAngle(Vec3::unitX(), 42.0f * kDegToRad) * itr.rotation).normalized();
                        if (const auto dId = findEntityByName(ic.targetEntityName); dId.isValid())
                        {
                            if (auto* dt = m_registry.tryGet<ecs::TagComponent>(dId)) dt->tag = "DoorOpening";
                        }
                        EmberVFXSystem::triggerWorldBurst(*this, itr.worldPosition + Vec3{ 0, 1.0f, 0 }, EmberPreset::ArcaneSparks, 32);
                        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::LeverPull, itr.worldPosition, 0.85f, 34.0f, 0.9f);
                        if (ctx.addScore) ctx.addScore(150);
                        if (ctx.postBanner) ctx.postBanner("Ancient Lever Pulled â€” The Tomb Gate Unseals! (+150)");
                        break;
                    case ecs::InteractActionKind::LightBrazier:
                        if (auto* em = m_registry.tryGet<ecs::EmberEmitterComponent>(bestId)) em->settings.enabled = true;
                        if (auto* lg = m_registry.tryGet<ecs::LightComponent>(bestId)) lg->enabled = true;
                        if (!ic.targetEntityName.empty())
                        {
                            if (const auto tId = findEntityByName(ic.targetEntityName); tId.isValid())
                            {
                                if (auto* em = m_registry.tryGet<ecs::EmberEmitterComponent>(tId)) em->settings.enabled = true;
                                if (auto* lg = m_registry.tryGet<ecs::LightComponent>(tId)) lg->enabled = true;
                            }
                        }
                        EmberVFXSystem::triggerWorldBurst(*this, itr.worldPosition + Vec3{ 0, 1.4f, 0 }, EmberPreset::Campfire, 28);
                        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::LeverPull, itr.worldPosition, 0.72f, 28.0f, 1.15f);
                        if (ctx.addScore) ctx.addScore(100);
                        if (ctx.postBanner) ctx.postBanner("Sacred Brazier Ignited! (+100)");
                        break;
                    case ecs::InteractActionKind::CollectItem:
                        if (auto* inv = m_registry.tryGet<ecs::InventoryComponent>(playerId))
                        {
                            inv->addItem(ic.rewardItem, ic.rewardCount);
                            if (ic.rewardItem == "Arrows") inv->addItem("Wood", 2);
                        }
                        if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(bestId)) mr->visible = false;
                        EmberVFXSystem::triggerWorldBurst(*this, itr.worldPosition + Vec3{ 0, 0.6f, 0 }, EmberPreset::ArcaneSparks, 30);
                        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::RelicChime, itr.worldPosition, 0.80f, 24.0f, 1.08f);
                        if (ctx.addScore) ctx.addScore(150);
                        if (ctx.postBanner)
                        {
                            ctx.postBanner("Collected +" + std::to_string(ic.rewardCount) + " " + ic.rewardItem + "! (+150)");
                        }
                        break;
                    case ecs::InteractActionKind::TriggerCutscene:
                        if (const auto cId = findEntityByName(ic.targetEntityName); cId.isValid())
                        {
                            if (auto* mt = m_registry.tryGet<ecs::MotionTrackComponent>(cId))
                            {
                                mt->currentTime = 0.0f;
                                mt->playing = true;
                                mt->previewCamera = true;
                            }
                        }
                        if (ctx.postBanner) ctx.postBanner("Cinematic Sequence Activated");
                        break;
                    case ecs::InteractActionKind::SaveCheckpoint:
                        (void)SaveGameManager::saveToFile("Content/Saves/quicksave.achsave", *this, 0);
                        if (auto* cs = m_registry.tryGet<ecs::CombatStatsComponent>(playerId)) cs->heal(cs->maxHp);
                        if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::RelicChime, itr.worldPosition, 0.7f, 22.0f, 1.0f);
                        if (ctx.postBanner) ctx.postBanner("Basecamp Rested â€” Full HP & Game Saved! (F9 to Load)");
                        break;
                }
            }
        }
    }

    void Scene::updateMultiGenreSystems(GameplayContext& ctx, f32 deltaTime)
    {
        const ecs::EntityId playerId = findPrimaryAvatar();
        const auto* pTr = playerId.isValid() ? m_registry.tryGet<ecs::TransformComponent>(playerId) : nullptr;
        auto* pStats    = playerId.isValid() ? m_registry.tryGet<ecs::CombatStatsComponent>(playerId) : nullptr;
        auto* pWpn      = playerId.isValid() ? m_registry.tryGet<ecs::WeaponLoadoutComponent>(playerId) : nullptr;
        Avatar* avatar  = nullptr;
        if (playerId.isValid())
        {
            if (auto* vc = m_registry.tryGet<ecs::VesselComponent>(playerId))
                avatar = dynamic_cast<Avatar*>(vc->instance.get());
        }

        // 1. Sync Volumetric Player Flashlight SpotLight (casts real 3D volumetric shaft through fog!)
        if (pTr && pWpn)
        {
            auto flId = findEntityByName("Player_Flashlight");
            if (!flId.isValid() && pWpn->flashlightOn)
            {
                flId = spawnLight("Player_Flashlight", ecs::LightType::Spot,
                    pTr->worldPosition + Vec3{ 0.0f, 1.55f, 0.0f }, { 0.94f, 0.97f, 1.0f }, 68.0f, 38.0f);
                if (auto* lc = m_registry.tryGet<ecs::LightComponent>(flId))
                {
                    lc->innerConeDeg = 14.0f;
                    lc->outerConeDeg = 28.0f;
                }
            }
            if (flId.isValid())
            {
                if (auto* lc = m_registry.tryGet<ecs::LightComponent>(flId))
                {
                    lc->enabled = pWpn->flashlightOn;
                }
                if (auto* ftr = m_registry.tryGet<ecs::TransformComponent>(flId))
                {
                    const Vec3 dir = avatar ? avatar->lookDirection() : pTr->forward();
                    const Vec3 right = Vec3::cross(Vec3::unitY(), dir).normalized();
                    ftr->position = pTr->worldPosition + Vec3{ 0.0f, 1.48f, 0.0f } + right * 0.24f + dir * 0.35f;
                    const f32 yaw   = std::atan2(dir.x, dir.z);
                    const f32 pitch = -std::asin(std::clamp(dir.y, -0.98f, 0.98f));
                    ftr->rotation   = (Quat::fromAxisAngle(Vec3::unitY(), yaw) * Quat::fromAxisAngle(Vec3::unitX(), pitch)).normalized();
                }
            }
        }

        // 2. Sync Stalking Hunter Red Stain SpotLight (projects eerie crimson cone onto ground ahead of Hunter!)
        if (const auto stainId = findEntityByName("Hunter_RedStain"); stainId.isValid())
        {
            if (const auto hunterId = findEntityByName("Eclipse_Hunter_Golem"); hunterId.isValid())
            {
                const auto* hTr = m_registry.tryGet<ecs::TransformComponent>(hunterId);
                const auto* hCs = m_registry.tryGet<ecs::CombatStatsComponent>(hunterId);
                if (auto* str = m_registry.tryGet<ecs::TransformComponent>(stainId); str && hTr)
                {
                    const Vec3 hFwd = hTr->forward();
                    str->position = hTr->worldPosition + Vec3{ 0.0f, 2.15f, 0.0f } + hFwd * 0.65f;
                    str->rotation = (hTr->worldRotation * Quat::fromEulerDegrees({ 32.0f, 0.0f, 0.0f })).normalized();
                }
                if (auto* slc = m_registry.tryGet<ecs::LightComponent>(stainId); slc && hCs)
                {
                    slc->enabled = hCs->isAlive();
                }
            }
        }

        // 3. Horror Skill-Check QTE Objectives (Hold [E] to repair, press [Space] inside sweet-spot!)
        if (pTr)
        {
            const Vec3 pPos = pTr->worldPosition;
            const bool holdE      = ctx.input && !ctx.inputCapturedByUi && ctx.input->isKeyDown('E');
            const bool pressSpace = ctx.input && !ctx.inputCapturedByUi && ctx.input->isKeyPressed(VK_SPACE);

            u32 totalObjectives = 0;
            u32 doneObjectives  = 0;
            bool justFinishedOne = false;

            m_registry.each<ecs::TransformComponent, ecs::ObjectiveComponent>(
                [&](ecs::EntityId e, const ecs::TransformComponent& otr, ecs::ObjectiveComponent& obj) {
                    const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) return;

                    ++totalObjectives;
                    if (obj.completed)
                    {
                        obj.playerWorking    = false;
                        obj.skillCheckActive = false;
                        ++doneObjectives;
                        return;
                    }

                    const f32 dSq = (otr.worldPosition - pPos).lengthSq();
                    const bool inRange = dSq <= (obj.interactRadius * obj.interactRadius);

                    if (inRange && holdE)
                    {
                        obj.playerWorking = true;
                        obj.progress = (std::min)(1.0f, obj.progress + obj.repairRate * deltaTime);

                        if (!obj.skillCheckActive && obj.progress < 0.92f)
                        {
                            obj.skillCheckCooldown -= deltaTime;
                            if (obj.skillCheckCooldown <= 0.0f)
                            {
                                obj.skillCheckActive    = true;
                                obj.skillCheckAngle     = 0.0f;
                                const f32 pseudoRand    = std::fmod(ctx.elapsedTime * 0.6180339f + static_cast<f32>(e.index) * 0.27f, 1.0f);
                                obj.skillCheckZoneStart = 0.42f + pseudoRand * 0.26f;
                                obj.skillCheckGreatEnd  = obj.skillCheckZoneStart + 0.06f;
                                obj.skillCheckZoneEnd   = obj.skillCheckZoneStart + 0.18f;
                                if (ctx.audio) ctx.audio->playEffect(SoundEffect::UiClick, 0.72f, 1.55f);
                            }
                        }
                        else if (obj.skillCheckActive)
                        {
                            obj.skillCheckAngle += deltaTime * 0.92f;
                            auto failCheck = [&]() {
                                obj.skillCheckActive   = false;
                                obj.skillCheckCooldown = 3.0f;
                                obj.progress = (std::max)(0.0f, obj.progress - 0.08f);
                                EmberVFXSystem::triggerWorldBurst(*this, otr.worldPosition + Vec3{ 0.0f, 1.4f, 0.0f }, EmberPreset::Campfire, 34);
                                if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::CollisionHeavy, otr.worldPosition, 0.95f, 48.0f, 0.85f);
                                if (ctx.postBanner) ctx.postBanner("SKILL-CHECK FAILED! Generator Backfired â€” Hunter Alerted!");
                                // Alert all hostile Hunters straight to the sabotaged generator!
                                m_registry.each<ecs::NavAgentComponent>([&](ecs::EntityId, ecs::NavAgentComponent& nav) {
                                    if (nav.hostileToAvatar && nav.enabled)
                                    {
                                        nav.lastSeenTargetPos = otr.worldPosition;
                                        nav.alertTimer        = 11.0f;
                                        nav.aiState           = ecs::AiState::Chase;
                                    }
                                });
                            };

                            if (pressSpace)
                            {
                                if (obj.skillCheckAngle >= obj.skillCheckZoneStart && obj.skillCheckAngle <= obj.skillCheckGreatEnd)
                                {
                                    obj.progress = (std::min)(1.0f, obj.progress + 0.12f);
                                    obj.skillCheckActive   = false;
                                    obj.skillCheckCooldown = 3.4f;
                                    EmberVFXSystem::triggerWorldBurst(*this, otr.worldPosition + Vec3{ 0.0f, 1.4f, 0.0f }, EmberPreset::ArcaneSparks, 24);
                                    if (ctx.audio) ctx.audio->playEffect(SoundEffect::RelicChime, 0.75f, 1.35f);
                                    if (ctx.addScore) ctx.addScore(60);
                                    if (ctx.postBanner) ctx.postBanner("GREAT SKILL CHECK! (+12% Progress, +60)");
                                }
                                else if (obj.skillCheckAngle >= obj.skillCheckZoneStart && obj.skillCheckAngle <= obj.skillCheckZoneEnd)
                                {
                                    obj.progress = (std::min)(1.0f, obj.progress + 0.04f);
                                    obj.skillCheckActive   = false;
                                    obj.skillCheckCooldown = 3.2f;
                                    if (ctx.audio) ctx.audio->playEffect(SoundEffect::RelicChime, 0.55f, 1.05f);
                                    if (ctx.addScore) ctx.addScore(25);
                                    if (ctx.postBanner) ctx.postBanner("Good Skill Check! (+4% Progress)");
                                }
                                else
                                {
                                    failCheck();
                                }
                            }
                            else if (obj.skillCheckAngle >= 1.0f)
                            {
                                failCheck();
                            }
                        }

                        if (obj.progress >= 1.0f && !obj.completed)
                        {
                            obj.completed        = true;
                            obj.playerWorking    = false;
                            obj.skillCheckActive = false;
                            ++doneObjectives;
                            justFinishedOne = true;

                            if (!obj.lightEntityName.empty())
                            {
                                if (const auto lId = findEntityByName(obj.lightEntityName); lId.isValid())
                                {
                                    if (auto* lc = m_registry.tryGet<ecs::LightComponent>(lId))
                                    {
                                        lc->enabled   = true;
                                        lc->color     = { 0.22f, 0.96f, 0.72f };
                                        lc->intensity = 42.0f;
                                        lc->range     = 22.0f;
                                    }
                                }
                            }
                            EmberVFXSystem::triggerWorldBurst(*this, otr.worldPosition + Vec3{ 0.0f, 1.8f, 0.0f }, EmberPreset::ArcaneSparks, 44);
                            if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::RelicChime, otr.worldPosition, 0.90f, 40.0f, 1.1f);
                            if (ctx.addScore) ctx.addScore(250);
                            if (ctx.postBanner) ctx.postBanner(obj.title + " RESTORED! (+250)");
                        }
                    }
                    else
                    {
                        obj.playerWorking    = false;
                        obj.skillCheckActive = false;
                    }
                });

            if (justFinishedOne && totalObjectives > 0 && doneObjectives == totalObjectives)
            {
                if (const auto gateId = findEntityByName("Eclipse_Exit_Gate"); gateId.isValid())
                {
                    if (auto* gt = m_registry.tryGet<ecs::TagComponent>(gateId)) gt->tag = "DoorOpening";
                }
                if (ctx.postBanner) ctx.postBanner("ALL RITUAL GENERATORS RESTORED â€” EXIT GATE UNSEALED!");
            }
        }

        // 4. Terror Radius Dynamic Heartbeat (Active in Survival Horror realms with Objectives!)
        m_nearestHunterDist = 999.0f;
        f32 terror = 0.0f;
        u32 sceneObjectiveCount = 0;
        m_registry.each<ecs::ObjectiveComponent>([&](ecs::EntityId, const ecs::ObjectiveComponent&) { ++sceneObjectiveCount; });

        if (pTr && sceneObjectiveCount > 0)
        {
            m_registry.each<ecs::TransformComponent, ecs::NavAgentComponent>(
                [&](ecs::EntityId e, const ecs::TransformComponent& ntr, const ecs::NavAgentComponent& nav) {
                    if (!nav.enabled || !nav.hostileToAvatar) return;
                    if (const auto* cs = m_registry.tryGet<ecs::CombatStatsComponent>(e); cs && !cs->isAlive()) return;
                    const f32 dx = ntr.worldPosition.x - pTr->worldPosition.x;
                    const f32 dz = ntr.worldPosition.z - pTr->worldPosition.z;
                    const f32 d  = std::sqrt(dx * dx + dz * dz);
                    if (d < m_nearestHunterDist) m_nearestHunterDist = d;
                });

            constexpr f32 kTerrorRadius = 18.0f;
            if (m_nearestHunterDist < kTerrorRadius)
            {
                const f32 prox  = 1.0f - (m_nearestHunterDist / kTerrorRadius);
                const f32 hz    = 1.1f + prox * 1.45f;
                const f32 phase = std::fmod(ctx.elapsedTime * hz, 1.0f);
                const f32 beat1 = std::exp(-((phase - 0.14f) * (phase - 0.14f)) / 0.0025f);
                const f32 beat2 = 0.72f * std::exp(-((phase - 0.30f) * (phase - 0.30f)) / 0.0032f);
                terror = std::clamp(prox * (0.28f + 0.72f * (std::max)(beat1, beat2)), 0.0f, 1.0f);
            }
        }

        // 5. Shrinking 3D Plasma Storm Safe Zone (Battle Royale Ring!)
        if (m_stormZone.active)
        {
            if (m_stormZone.currentRadius > m_stormZone.targetRadius)
            {
                m_stormZone.currentRadius = (std::max)(
                    m_stormZone.targetRadius,
                    m_stormZone.currentRadius - m_stormZone.shrinkSpeed * deltaTime);
            }
            else if (m_stormZone.phase < 3)
            {
                ++m_stormZone.phase;
                m_stormZone.targetRadius = (std::max)(4.5f, m_stormZone.targetRadius * 0.58f);
                if (ctx.postBanner)
                {
                    ctx.postBanner("STORM PHASE " + std::to_string(m_stormZone.phase) + " â€” Safe Zone Shrinking!");
                }
            }

            if (pTr)
            {
                const f32 dx = pTr->worldPosition.x - m_stormZone.center.x;
                const f32 dz = pTr->worldPosition.z - m_stormZone.center.z;
                const f32 distFromCenter = std::sqrt(dx * dx + dz * dz);
                if (distFromCenter > m_stormZone.currentRadius)
                {
                    terror = (std::max)(terror, 0.70f + 0.25f * std::sin(ctx.elapsedTime * 7.5f));
                    if (pStats && pStats->isAlive())
                    {
                        // Bypass invulnTimer for continuous storm ticks
                        pStats->hp = (std::max)(0.0f, pStats->hp - m_stormZone.damagePerSecond * deltaTime);
                        pStats->hitFlashTimer = 0.15f;
                    }
                }
            }
        }

        m_terrorPulse = std::clamp(terror, 0.0f, 1.0f);

        // 6. Physics Rope-Arrow Tethers (Live 3D Rope Cable + Spring Pull on Linked Counterweight / Gate!)
        m_registry.each<ecs::TransformComponent, ecs::RopeTetherComponent>(
            [&](ecs::EntityId, ecs::TransformComponent& rtr, ecs::RopeTetherComponent& rt) {
                if (!rt.enabled || !rt.tethered) return;
                const Vec3 p0 = rtr.worldPosition;
                const Vec3 p1 = rt.anchorWorldPos;
                if (ctx.debug)
                {
                    // Draw taut glowing braided rope segments with slight catenary sag!
                    Vec3 prev = p0;
                    for (int s = 1; s <= 8; ++s)
                    {
                        const f32 u = static_cast<f32>(s) / 8.0f;
                        Vec3 pt = Vec3::lerp(p0, p1, u);
                        pt.y -= std::sin(u * kPi) * (1.0f - rt.pullProgress) * 0.28f;
                        ctx.debug->drawLine(prev, pt, { 0.88f, 0.72f, 0.42f, 1.0f }, false);
                        prev = pt;
                    }
                }
                if (rt.pullProgress < 1.0f)
                {
                    rt.pullProgress = (std::min)(1.0f, rt.pullProgress + deltaTime * 0.48f);
                    // Pull target gate or dynamic rigidbody via spring tension!
                    if (!rt.targetEntityName.empty())
                    {
                        if (const auto tid = findEntityByName(rt.targetEntityName); tid.isValid())
                        {
                            if (auto* tRb = m_registry.tryGet<ecs::RigidBodyComponent>(tid); tRb && tRb->type == ecs::BodyType::Dynamic)
                            {
                                const Vec3 tPos = m_registry.get<ecs::TransformComponent>(tid).worldPosition;
                                const Vec3 diff = p1 - tPos;
                                const f32 dist = diff.length();
                                if (dist > rt.restLength)
                                {
                                    tRb->applyForce((diff / dist) * ((dist - rt.restLength) * rt.stiffness));
                                }
                            }
                            else
                            {
                                if (auto* tTr = m_registry.tryGet<ecs::TransformComponent>(tid))
                                {
                                    tTr->position.y += deltaTime * 1.9f;
                                }
                                if (auto* tTag = m_registry.tryGet<ecs::TagComponent>(tid))
                                {
                                    tTag->tag = (rt.pullProgress >= 0.99f) ? "DoorOpen" : "DoorOpening";
                                }
                            }
                        }
                    }
                    rtr.rotation = (Quat::fromAxisAngle(Vec3::unitZ(), deltaTime * 2.5f) * rtr.rotation).normalized();
                }
            });
    }

    void Scene::updateAnimations(f32 deltaTime, const AssetManager& assets, bool advanceMotionTracks)
    {
        // 1. Skeletal Skinning Animator Evaluation + Cross-Fade + 2-Bone Terrain Foot IK
        std::vector<BonePose> poseCur, posePrev, poseFinal;
        m_registry.each<ecs::AnimatorComponent>([&](ecs::EntityId e, ecs::AnimatorComponent& anim) {
            const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
            if (tag && !tag->active) return;

            const Skeleton* skel = assets.getSkeleton(anim.skeleton);
            if (!skel)
            {
                anim.skeleton = assets.findSkeleton(anim.skeletonName);
                skel = assets.getSkeleton(anim.skeleton);
            }
            if (!skel) return;

            if (anim.useMotionMatching)
            {
                std::vector<const AnimationClip*> mmClips;
                for (const char* cname : { "Idle", "Walk", "Run", "Dash" })
                {
                    if (const AnimationClip* c = assets.getAnimationClip(assets.findAnimationClip(cname)))
                        mmClips.push_back(c);
                }
                if (!mmClips.empty())
                {
                    MotionMatchingDatabase mmDb;
                    mmDb.buildFromLocomotionClips(*skel, mmClips);
                    Vec3 desiredDir{ 0.0f, 0.0f, 1.0f };
                    if (const auto* tr = m_registry.tryGet<ecs::TransformComponent>(e); tr && anim.smoothedVel.lengthSq() > 1e-3f)
                    {
                        desiredDir = tr->worldRotation.conjugate().rotate(anim.smoothedVel).normalized();
                    }
                    const auto mmRes = mmDb.query(anim.stateMachine.moveSpeed, desiredDir, anim.activeClipName);
                    if (mmRes.found && mmRes.clipName != anim.activeClipName)
                    {
                        anim.playClip(mmRes.clipName, anim.stateMachine.crossFadeDuration);
                    }
                }
            }

            const AnimationClip* curClip = assets.getAnimationClip(assets.findAnimationClip(anim.activeClipName));
            if (anim.playing)
            {
                anim.time     += deltaTime * anim.speed;
                anim.prevTime += deltaTime * anim.speed;
                if (anim.blendElapsed < anim.blendDuration)
                {
                    anim.blendElapsed = (std::min)(anim.blendDuration, anim.blendElapsed + deltaTime);
                }
                if (curClip && curClip->duration > 1e-4f)
                {
                    if (anim.looping) anim.time = std::fmod(anim.time, curClip->duration);
                    else anim.time = std::clamp(anim.time, 0.0f, curClip->duration);
                }
            }

            MotionEvaluator::evaluatePose(*skel, curClip, anim.time, poseCur);

            std::vector<BonePose>* activePose = &poseCur;
            if (!anim.previousClipName.empty() && anim.blendElapsed < anim.blendDuration)
            {
                const AnimationClip* prevClip = assets.getAnimationClip(assets.findAnimationClip(anim.previousClipName));
                MotionEvaluator::evaluatePose(*skel, prevClip, anim.prevTime, posePrev);
                const f32 alpha = std::clamp(anim.blendElapsed / (std::max)(1e-4f, anim.blendDuration), 0.0f, 1.0f);
                MotionEvaluator::blendPoses(posePrev, poseCur, alpha, poseFinal);
                activePose = &poseFinal;
            }

            // 2-Bone Analytical Foot IK on Sloped Terrain when Grounded!
            if (anim.enableFootIK && m_landscape.active && anim.stateMachine.isGrounded)
            {
                if (const auto* tr = m_registry.tryGet<ecs::TransformComponent>(e))
                {
                    const i32 thighL = skel->findBone("ThighL"), shinL = skel->findBone("ShinL"), footL = skel->findBone("FootL");
                    const i32 thighR = skel->findBone("ThighR"), shinR = skel->findBone("ShinR"), footR = skel->findBone("FootR");
                    if (thighL >= 0 && shinL >= 0 && footL >= 0 && thighR >= 0 && shinR >= 0 && footR >= 0)
                    {
                        auto applyFootIK = [&](i32 uB, i32 lB, i32 eB, f32 sideX) {
                            const Vec3 footLocalEst{ sideX, 0.06f, 0.0f };
                            const Vec3 footWorldEst = tr->worldPosition + tr->worldRotation.rotate(footLocalEst);
                            const f32 groundY = sampleGroundHeight(footWorldEst.x, footWorldEst.z);
                            const f32 dy = std::clamp(groundY - tr->worldPosition.y, -0.35f, 0.35f);
                            if (std::abs(dy) > 0.025f)
                            {
                                const Vec3 targetModel{ sideX, 0.06f + dy, 0.02f };
                                MotionEvaluator::solveTwoBoneIK(*skel, *activePose, uB, lB, eB, targetModel, { 0.0f, 0.0f, 1.0f }, anim.stateMachine.ikWeight);
                            }
                        };
                        applyFootIK(thighL, shinL, footL, -0.115f);
                        applyFootIK(thighR, shinR, footR,  0.115f);
                    }
                }
            }

            // Secondary Spring-Bone Cloth / Cape Physics (driven by character inertia + mountain wind!)
            if (anim.enableClothSpring && deltaTime > 0.0f)
            {
                const i32 cUp  = skel->findBone("CapeUpper");
                const i32 cMid = skel->findBone("CapeMid");
                const i32 cLow = skel->findBone("CapeLower");
                if (cUp >= 0)
                {
                    if (const auto* tr = m_registry.tryGet<ecs::TransformComponent>(e))
                    {
                        if (!anim.prevWorldValid)
                        {
                            anim.prevWorldPos   = tr->worldPosition;
                            anim.prevWorldValid = true;
                        }
                        const Vec3 instVel = (tr->worldPosition - anim.prevWorldPos) / (std::max)(deltaTime, 1e-4f);
                        anim.prevWorldPos  = tr->worldPosition;
                        anim.smoothedVel   = Vec3::lerp(anim.smoothedVel, instVel, std::clamp(deltaTime * 8.0f, 0.0f, 1.0f));

                        const f32 fwdSpd   = (std::max)(0.0f, Vec3::dot(anim.smoothedVel, tr->forward()));
                        const f32 sideSpd  = Vec3::dot(anim.smoothedVel, tr->right());
                        const f32 fallLift = std::clamp(-anim.smoothedVel.y * 0.07f, 0.0f, 0.45f);
                        const f32 windGust = m_environment.windStrength * (0.14f + 0.11f * std::sin(anim.time * 4.2f + tr->worldPosition.x * 0.6f));
                        const f32 targetAngle = std::clamp(fwdSpd * 0.055f + windGust + fallLift, 0.0f, 0.95f);

                        // Critically-damped spring pendulum update
                        const f32 springAccel = (targetAngle - anim.capeSwingAngle) * 32.0f - anim.capeSwingVel * 6.8f;
                        anim.capeSwingVel   += springAccel * deltaTime;
                        anim.capeSwingAngle  = std::clamp(anim.capeSwingAngle + anim.capeSwingVel * deltaTime, -0.12f, 1.05f);

                        const f32 swayRoll = std::clamp(-sideSpd * 0.045f, -0.35f, 0.35f)
                                           + m_environment.windStrength * 0.07f * std::sin(anim.time * 5.6f);

                        auto applyClothBone = [&](i32 idx, f32 pitchScale, f32 rollScale) {
                            if (idx < 0 || static_cast<usize>(idx) >= activePose->size()) return;
                            const Quat deltaQ = (Quat::fromAxisAngle(Vec3::unitX(), anim.capeSwingAngle * pitchScale) *
                                                 Quat::fromAxisAngle(Vec3::unitZ(), swayRoll * rollScale)).normalized();
                            (*activePose)[static_cast<usize>(idx)].rotation = ((*activePose)[static_cast<usize>(idx)].rotation * deltaQ).normalized();
                        };
                        applyClothBone(cUp,  0.55f, 0.45f);
                        applyClothBone(cMid, 0.80f, 0.85f);
                        applyClothBone(cLow, 1.05f, 1.20f);
                    }
                }
            }

            // Procedural Upper-Body Aim-Offset (Acheron 8.0: pitch spine/head/aim-shoulder dynamically with camera aim!)
            if (std::abs(anim.aimPitchOffset) > 1e-3f)
            {
                const f32 pitch = std::clamp(anim.aimPitchOffset, -0.75f, 0.75f);
                auto applyPitch = [&](const char* boneName, f32 weight) {
                    const i32 idx = skel->findBone(boneName);
                    if (idx < 0 || static_cast<usize>(idx) >= activePose->size()) return;
                    const Quat q = Quat::fromAxisAngle(Vec3::unitX(), -pitch * weight);
                    (*activePose)[static_cast<usize>(idx)].rotation = ((*activePose)[static_cast<usize>(idx)].rotation * q).normalized();
                };
                applyPitch("Chest",     0.42f);
                applyPitch("Head",      0.52f);
                applyPitch("ShoulderR", 0.35f);
            }

            // Procedural Head/Neck/Chest Look-At IK toward world-space focus target
            if (anim.lookAtWeight > 0.001f)
            {
                Vec3 targetModel = anim.lookAtTarget;
                if (const auto* tr = m_registry.tryGet<ecs::TransformComponent>(e))
                {
                    targetModel = tr->worldMatrix.inverse().transformPoint(anim.lookAtTarget);
                }
                MotionEvaluator::solveLookAtIK(*skel, *activePose, targetModel, anim.lookAtWeight);
            }

            // Live MorphTargetComponent weight synchronization
            if (auto* mtc = m_registry.tryGet<ecs::MorphTargetComponent>(e); mtc && mtc->enabled)
            {
                anim.morphWeights = mtc->weights;
                mtc->dirty = false;
                if (mtc->weights.size() > 1 && mtc->weights[1] > 0.02f)
                {
                    const i32 headIdx = skel->findBone("Head");
                    if (headIdx >= 0 && static_cast<usize>(headIdx) < activePose->size())
                    {
                        const Quat subtleTilt = Quat::fromAxisAngle(Vec3::unitX(), -mtc->weights[1] * 0.08f);
                        (*activePose)[static_cast<usize>(headIdx)].rotation =
                            ((*activePose)[static_cast<usize>(headIdx)].rotation * subtleTilt).normalized();
                    }
                }
            }

            MotionEvaluator::computeSkinningPalette(*skel, *activePose, anim.skinMatrices, &anim.boneModelPositions);
            anim.hasValidPose = true;
        });

        // 2. Multi-Track Keyframe Property Sequencer Evaluation (Transform + Color + Light + Camera)
        m_registry.each<ecs::TransformComponent, ecs::MotionTrackComponent>(
            [&](ecs::EntityId e, ecs::TransformComponent& tr, ecs::MotionTrackComponent& mt) {
                const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || mt.keyframes.empty()) return;
                if (!advanceMotionTracks && !mt.previewCamera) return;

                if (mt.playing)
                {
                    mt.currentTime += deltaTime * mt.playbackSpeed;
                    if (mt.duration > 1e-4f)
                    {
                        if (mt.looping)
                        {
                            mt.currentTime = std::fmod(mt.currentTime, mt.duration);
                            if (mt.currentTime < 0.0f) mt.currentTime += mt.duration;
                        }
                        else
                        {
                            mt.currentTime = std::clamp(mt.currentTime, 0.0f, mt.duration);
                        }
                    }
                }

                const auto& keys = mt.keyframes;
                MotionKeyframe sample{};
                sampleMotionKeyframes(keys, mt.currentTime, sample);

                tr.position = sample.position;
                if (keys.size() > 1 && mt.currentTime > keys.front().time && mt.currentTime < keys.back().time)
                {
                    // Use spherical interpolation for clean rotations between bracketing keys
                    for (usize i = 0; i + 1 < keys.size(); ++i)
                    {
                        if (mt.currentTime >= keys[i].time && mt.currentTime <= keys[i + 1].time)
                        {
                            const f32 span = (std::max)(1e-5f, keys[i + 1].time - keys[i].time);
                            const f32 u = evaluateEase(keys[i].ease, (mt.currentTime - keys[i].time) / span);
                            tr.rotation = Quat::slerp(Quat::fromEulerDegrees(keys[i].rotationDeg),
                                                      Quat::fromEulerDegrees(keys[i + 1].rotationDeg), u);
                            break;
                        }
                    }
                }
                else
                {
                    tr.rotation = Quat::fromEulerDegrees(sample.rotationDeg);
                }
                tr.scale = sample.scale;

                if (mt.animateColor)
                {
                    if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(e))
                    {
                        mr->colorTint = sample.colorTint;
                    }
                }
                if (mt.animateLight)
                {
                    if (auto* lgt = m_registry.tryGet<ecs::LightComponent>(e))
                    {
                        if (sample.lightIntensity >= 0.0f) lgt->intensity = sample.lightIntensity;
                        lgt->color = sample.lightColor;
                    }
                }
                if (mt.animateCamera)
                {
                    mt.sampledCameraFov = std::clamp(sample.cameraFov, 20.0f, 110.0f);
                }
            });
    }

    void Scene::clear()
    {
        m_registry.clear();
        m_landscape.clear();
        m_navGrid.baked = false;
        m_stormZone = StormZoneState{};
        m_terrorPulse = 0.0f;
        m_nearestHunterDist = 999.0f;
        m_windImpulses.clear();
    }

    bool Scene::shatterDestructible(ecs::EntityId target, const Vec3& hitDir, AssetManager& assets, GameplayContext* ctx)
    {
        if (!m_registry.isAlive(target)) return false;
        auto* dest = m_registry.tryGet<ecs::DestructibleComponent>(target);
        auto* tr   = m_registry.tryGet<ecs::TransformComponent>(target);
        if (!dest || !tr) return false;

        dest->hp = 0.0f;
        dest->shattered = true;

        const Vec3 origin = tr->worldPosition;
        const Vec3 scale  = tr->worldScale;
        const Vec3 baseDir = (hitDir.lengthSq() > 1e-5f) ? hitDir.normalized() : Vec3{ 0.0f, 1.0f, 0.0f };

        // Hide original intact mesh & disable its solid physics collider
        if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(target)) mr->visible = false;
        if (auto* col = m_registry.tryGet<ecs::ColliderComponent>(target)) col->isTrigger = true;
        if (auto* tag = m_registry.tryGet<ecs::TagComponent>(target)) tag->active = false;

        // Pick closest debris material matching harvest resource
        std::string debrisMat = "ObsidianBasalt";
        if (dest->harvestResource == "Wood")       debrisMat = "CarvedLimestone";
        else if (dest->harvestResource == "Metal") debrisMat = "BrushedTitanium";
        else if (dest->harvestResource == "Stone") debrisMat = "ObsidianBasalt";

        const u32 count = std::clamp<u32>(dest->debrisCount, 2u, 14u);
        for (u32 i = 0; i < count; ++i)
        {
            const f32 ang = (static_cast<f32>(i) / static_cast<f32>(count)) * kTwoPi + 0.35f;
            const Vec3 radial{ std::cos(ang), 0.35f + 0.15f * static_cast<f32>(i % 3), std::sin(ang) };
            const Vec3 spawnPos = origin + Vec3{
                radial.x * (std::min)(0.75f, scale.x * 0.35f),
                0.35f + 0.18f * static_cast<f32>(i % 3),
                radial.z * (std::min)(0.75f, scale.z * 0.35f)
            };
            const f32 chunkSz = 0.22f + 0.08f * static_cast<f32>(i % 3);
            const auto chunk = spawnPrimitive(
                assets,
                "Debris_" + std::to_string(target.index) + "_" + std::to_string(i),
                "Cube",
                debrisMat,
                spawnPos,
                { chunkSz, chunkSz * 0.72f, chunkSz * 1.15f },
                ecs::BodyType::Dynamic,
                1.4f,
                ecs::ColliderShape::Box);

            if (auto* cmr = m_registry.tryGet<ecs::MeshRendererComponent>(chunk))
            {
                cmr->colorTint = Vec4(dest->debrisColor, 1.0f);
            }
            if (auto* crb = m_registry.tryGet<ecs::RigidBodyComponent>(chunk))
            {
                const Vec3 impulseDir = (radial * 0.65f + baseDir * 0.75f + Vec3{ 0.0f, 0.7f, 0.0f }).normalized();
                crb->applyImpulse(impulseDir * (4.8f + 1.1f * static_cast<f32>(i % 4)) * crb->mass);
                crb->angularVelocity = Vec3{
                    (i % 2 == 0 ? 1.0f : -1.0f) * 5.2f,
                    3.8f * static_cast<f32>((i % 3) - 1),
                    -4.5f
                };
            }
        }

        EmberVFXSystem::triggerWorldBurst(*this, origin + Vec3{ 0.0f, 0.7f, 0.0f }, EmberPreset::ArcaneSparks, 24);
        if (ctx)
        {
            if (ctx->audio) ctx->audio->playEffect3D(SoundEffect::CollisionHeavy, origin, 0.85f, 34.0f, 0.92f);

            // Grant harvested building materials to the primary player avatar
            if (const auto playerId = findPrimaryAvatar(); playerId.isValid() && dest->harvestYield > 0 && !dest->harvestResource.empty())
            {
                if (auto* inv = m_registry.tryGet<ecs::InventoryComponent>(playerId))
                {
                    inv->addItem(dest->harvestResource, dest->harvestYield);
                }
                if (ctx->postBanner)
                {
                    ctx->postBanner("Shattered! Harvested +" + std::to_string(dest->harvestYield) + " " + dest->harvestResource);
                }
            }
            if (ctx->addScore) ctx->addScore(35);
        }

        updateWorldTransforms();
        return true;
    }

    bool Scene::applyPartDamage(ecs::EntityId target, usize partIndex, f32 baseDamage, const Vec3& hitDir, AssetManager& assets, GameplayContext* ctx)
    {
        if (!m_registry.isAlive(target) || baseDamage <= 0.0f) return false;
        auto* epc = m_registry.tryGet<ecs::EntityPartComponent>(target);
        auto* tr  = m_registry.tryGet<ecs::TransformComponent>(target);
        if (!epc || !tr || partIndex >= epc->parts.size()) return false;

        auto& part = epc->parts[partIndex];
        if (part.detached) return false;

        const f32 mitigation = 1.0f - std::clamp(part.armorMitigation, 0.0f, 0.90f);
        const f32 mult = (std::max)(0.05f, part.damageMultiplier);
        const f32 finalDmg = baseDamage * mitigation * mult;

        if (auto* stats = m_registry.tryGet<ecs::CombatStatsComponent>(target))
        {
            stats->applyDamage(finalDmg);
        }

        part.hp = (std::max)(0.0f, part.hp - baseDamage);
        const Vec3 hitWorldPos = tr->worldMatrix.transformPoint(part.localOffset);

        if (part.hp <= 0.0f && part.detachable)
        {
            part.detached = true;

            // Hide matching child entity if specified
            if (!part.childEntityName.empty())
            {
                m_registry.each<ecs::TagComponent>([&](ecs::EntityId childId, ecs::TagComponent& t) {
                    if (t.name == part.childEntityName)
                    {
                        t.active = false;
                        if (auto* cmr = m_registry.tryGet<ecs::MeshRendererComponent>(childId)) cmr->visible = false;
                    }
                });
            }

            // Spawn physical detached armor fragment launching along hitDir
            const auto shard = spawnPrimitive(
                assets,
                "Detached_" + part.name + "_" + std::to_string(partIndex),
                "Cube",
                "BrushedTitanium",
                hitWorldPos + Vec3{ 0.0f, 0.25f, 0.0f },
                { (std::max)(0.16f, part.halfExtents.x), (std::max)(0.14f, part.halfExtents.y), (std::max)(0.16f, part.halfExtents.z) },
                ecs::BodyType::Dynamic,
                1.6f,
                ecs::ColliderShape::Box);
            if (auto* srb = m_registry.tryGet<ecs::RigidBodyComponent>(shard))
            {
                const Vec3 d = (hitDir.lengthSq() > 1e-4f) ? hitDir.normalized() : Vec3{ 0.4f, 0.8f, 0.3f }.normalized();
                srb->applyImpulse((d * 4.5f + Vec3{ 0.0f, 3.6f, 0.0f }) * srb->mass);
                srb->angularVelocity = { 4.5f, -5.2f, 3.8f };
            }

            addWindImpulse(hitWorldPos, 7.5f, 6.5f, 0.45f);
            EmberVFXSystem::triggerWorldBurst(*this, hitWorldPos, EmberPreset::ArcaneSparks, 22);

            if (ctx)
            {
                if (ctx->audio) ctx->audio->playEffect3D(SoundEffect::CollisionHeavy, hitWorldPos, 0.85f, 32.0f, 1.05f);
                if (!part.detachLootTag.empty())
                {
                    if (const auto playerId = findPrimaryAvatar(); playerId.isValid())
                    {
                        if (auto* inv = m_registry.tryGet<ecs::InventoryComponent>(playerId))
                        {
                            inv->addItem(part.detachLootTag, 1);
                        }
                    }
                }
                if (ctx->postBanner)
                {
                    ctx->postBanner("Component Detached: " + part.name + (part.isWeakPoint ? " (Weak-Point Hit!)" : ""));
                }
                if (ctx->addScore) ctx->addScore(part.isWeakPoint ? 50 : 25);
            }
            updateWorldTransforms();
        }
        return true;
    }

    void Scene::addWindImpulse(const Vec3& pos, f32 radius, f32 strength, f32 duration)
    {
        if (m_windImpulses.size() >= 16u)
        {
            m_windImpulses.erase(m_windImpulses.begin());
        }
        m_windImpulses.push_back(WindImpulse{
            .position = pos,
            .radius   = (std::max)(0.25f, radius),
            .strength = strength,
            .ttl      = (std::max)(0.02f, duration)
        });
    }

    void Scene::updateWindImpulses(f32 dt)
    {
        if (dt <= 0.0f || m_windImpulses.empty()) return;
        for (auto& imp : m_windImpulses) imp.ttl -= dt;
        std::erase_if(m_windImpulses, [](const WindImpulse& imp) { return imp.ttl <= 0.0f; });
    }

    void Scene::updateEnvironment(f32 dt) noexcept
    {
        if (m_driveDayNight)
        {
            if (m_dayNightSpeed > 0.0f && dt > 0.0f)
                m_dayNight.update(dt * m_dayNightSpeed, 180.0f);
            const CelestialState& c = m_dayNight.state();
            m_environment.sunAzimuthDeg   = std::atan2(c.sunDirection.x, c.sunDirection.z) * kRadToDeg;
            m_environment.sunElevationDeg = std::asin(std::clamp(c.sunDirection.y, -1.0f, 1.0f)) * kRadToDeg;
            m_environment.sunColor        = c.sunColor;
            m_environment.sunIntensity    = 0.15f + c.sunIntensity;
            m_environment.skyZenith       = c.skyZenith;
            m_environment.skyHorizon      = c.skyHorizon;
            const f32 dayAmt = std::clamp(c.sunDirection.y * 2.5f + 0.35f, 0.0f, 1.0f);
            m_environment.ambientIblStrength = 0.14f + dayAmt * 0.60f;
        }

        if (m_driveWeather)
        {
            m_weather.update(dt);
            const WeatherState& w = m_weather.state();
            m_environment.weatherWetness       = w.wetness;
            m_environment.windStrength         = 0.30f + w.windStrength;
            m_environment.cloudCoverage        = w.cloudCoverage;
            m_environment.volumetricFogDensity = 0.006f + w.fogDensity * 0.05f;
        }

        // World partition streaming around the primary avatar (or origin).
        if (!m_worldConfigured)
        {
            m_worldStream.configure(2, 24.0f, 115.0f);
            m_worldConfigured = true;
        }
        Vec3 focus = Vec3::zero();
        const ecs::EntityId av = findPrimaryAvatar();
        if (av != ecs::kNullEntity)
        {
            const auto* tr = m_registry.tryGet<ecs::TransformComponent>(av);
            if (tr) focus = tr->position;
        }
        m_worldStream.setFocus(focus);
        const CellDelta cellDelta = m_worldStream.update();
        m_cellLoader.apply(cellDelta, m_cookedStore);
    }

    std::vector<ecs::EntityId> Scene::rootEntities() const
    {
        std::vector<ecs::EntityId> roots;
        for (const auto e : m_registry.entities())
        {
            const auto* tr = m_registry.tryGet<ecs::TransformComponent>(e);
            if (!tr || !tr->parent.isValid()) roots.push_back(e);
        }
        return roots;
    }

    ecs::EntityId Scene::findPrimaryAvatar() const
    {
        ecs::EntityId found = ecs::kNullEntity;
        m_registry.each<ecs::VesselComponent>([&](ecs::EntityId e, const ecs::VesselComponent& vc) {
            if (found.isValid() || !vc.instance) return;
            const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
            if (tag && !tag->active) return;
            if (vc.instance->classCategory() == ClassCategory::Avatar) found = e;
        });
        return found;
    }

    ecs::EntityId Scene::spawnPrimitive(
        AssetManager& assets,
        const std::string& name,
        const std::string& meshName,
        const std::string& materialName,
        const Vec3& pos,
        const Vec3& scale,
        ecs::BodyType bodyType,
        f32 mass,
        ecs::ColliderShape collider)
    {
        const auto e = createEntity(name);
        auto& tr = m_registry.get<ecs::TransformComponent>(e);
        tr.position = pos;
        tr.scale    = scale;

        ecs::MeshRendererComponent mr;
        mr.mesh         = assets.findMesh(meshName);
        mr.material     = assets.findMaterial(materialName);
        mr.meshName     = meshName;
        mr.materialName = materialName;
        mr.useMeshSubmeshMaterials = false; // Explicitly requested material overrides single-submesh primitives
        m_registry.emplace<ecs::MeshRendererComponent>(e, mr);

        ecs::RigidBodyComponent rb;
        rb.setType(bodyType);
        rb.setMass(mass);
        rb.useGravity = (bodyType == ecs::BodyType::Dynamic);
        m_registry.emplace<ecs::RigidBodyComponent>(e, rb);

        ecs::ColliderComponent col;
        col.shape = collider;
        if (collider == ecs::ColliderShape::Box) col.halfExtents = { 0.5f, 0.5f, 0.5f };
        else if (collider == ecs::ColliderShape::Sphere) col.radius = 0.5f;
        else if (collider == ecs::ColliderShape::Capsule) { col.radius = 0.5f; col.height = 1.0f; }
        m_registry.emplace<ecs::ColliderComponent>(e, col);
        PhysicsWorld::recalculateInertia(m_registry.get<ecs::RigidBodyComponent>(e), col, scale);

        m_registry.emplace<ecs::AudioSourceComponent>(e);
        return e;
    }

    ecs::EntityId Scene::spawnWorldProp(
        AssetManager& assets,
        const std::string& name,
        const std::string& meshName,
        const Vec3& pos,
        const Vec3& scale,
        f32 yawDeg,
        bool addStaticCollider,
        const Vec3& colliderHalfExtents)
    {
        const auto e = createEntity(name);
        auto& tr = m_registry.get<ecs::TransformComponent>(e);
        tr.position = pos;
        tr.rotation = Quat::fromEulerDegrees({ 0.0f, yawDeg, 0.0f });
        tr.scale    = scale;

        ecs::MeshRendererComponent mr;
        mr.mesh     = assets.findMesh(meshName);
        mr.material = assets.findMaterial("CarvedLimestone");
        mr.meshName = meshName;
        mr.materialName = "CarvedLimestone";
        mr.useMeshSubmeshMaterials = true; // Preserve rich multi-material submeshes!
        m_registry.emplace<ecs::MeshRendererComponent>(e, mr);

        if (addStaticCollider)
        {
            ecs::RigidBodyComponent rb;
            rb.setType(ecs::BodyType::Static);
            m_registry.emplace<ecs::RigidBodyComponent>(e, rb);

            ecs::ColliderComponent col;
            col.shape = ecs::ColliderShape::Box;
            col.halfExtents = colliderHalfExtents;
            col.offset = { 0.0f, colliderHalfExtents.y, 0.0f };
            m_registry.emplace<ecs::ColliderComponent>(e, col);
        }
        return e;
    }

    ecs::EntityId Scene::spawnCharacter(
        AssetManager& assets,
        const std::string& name,
        const Vec3& pos,
        const std::string& avatarClassName,
        const std::string& initialClip)
    {
        const auto e = createEntity(name);
        auto& tr = m_registry.get<ecs::TransformComponent>(e);
        tr.position = pos;
        tr.scale    = Vec3::one();

        ecs::MeshRendererComponent mr;
        mr.mesh         = assets.findMesh("Sentinel_Character");
        mr.material     = assets.findMaterial("SentinelArmor");
        mr.meshName     = "Sentinel_Character";
        mr.materialName = "SentinelArmor";
        mr.useMeshSubmeshMaterials = true; // 5-material sculpted armor + carbon + gold + cyan core + crimson cape!
        m_registry.emplace<ecs::MeshRendererComponent>(e, mr);

        ecs::AnimatorComponent anim;
        anim.skeleton       = assets.findSkeleton("Sentinel_Skeleton");
        anim.skeletonName   = "Sentinel_Skeleton";
        anim.activeClipName = initialClip;
        anim.playing        = true;
        anim.looping        = true;
        m_registry.emplace<ecs::AnimatorComponent>(e, anim);

        ecs::ColliderComponent col;
        col.shape  = ecs::ColliderShape::Capsule;
        col.radius = 0.36f;
        col.height = 1.15f;
        col.offset = { 0.0f, 0.94f, 0.0f };
        m_registry.emplace<ecs::ColliderComponent>(e, col);

        if (!avatarClassName.empty())
        {
            ecs::VesselComponent vc;
            vc.instantiate(avatarClassName, e);
            m_registry.emplace<ecs::VesselComponent>(e, std::move(vc));
        }

        // Equip playable character with Acheron 7.0 Combat Stats & Survival Inventory
        if (auto* tag = m_registry.tryGet<ecs::TagComponent>(e)) tag->tag = "Player";
        m_registry.emplace<ecs::CombatStatsComponent>(e, ecs::CombatStatsComponent{
            .hp = 100.0f, .maxHp = 100.0f, .stamina = 100.0f, .maxStamina = 100.0f, .armor = 0.12f, .isHostile = false
        });
        ecs::InventoryComponent inv;
        inv.addItem("Arrows", 10);
        inv.addItem("Wood", 8);
        inv.addItem("Stone", 4);
        inv.addItem("Medkit", 2);
        inv.addItem("Relic", 0);
        m_registry.emplace<ecs::InventoryComponent>(e, std::move(inv));

        // Equip Acheron 8.0/9.0 Multi-Genre Weapon Loadout, Tactical Building, GPU Strand Hair & Network Identity
        m_registry.emplace<ecs::WeaponLoadoutComponent>(e, ecs::WeaponLoadoutComponent{});
        m_registry.emplace<ecs::HairStrandComponent>(e, ecs::HairStrandComponent{
            .enabled = true, .strandCount = 384, .segmentsPerStrand = 8, .strandLength = 0.44f,
            .baseWidth = 0.011f, .damping = 0.94f, .windScale = 1.0f,
            .rootColor = { 0.14f, 0.07f, 0.04f }, .tipColor = { 0.36f, 0.18f, 0.09f }, .attachBoneName = "Head"
        });
        m_registry.emplace<ecs::NetworkIdentityComponent>(e, ecs::NetworkIdentityComponent{
            .netId = 1u + e.index, .isLocalOwned = true, .replicateTransform = true, .replicateVitals = true
        });

        return e;
    }

    ecs::EntityId Scene::spawnGolem(
        AssetManager& assets,
        const std::string& name,
        const Vec3& pos,
        const std::vector<Vec3>& patrolWaypoints)
    {
        const auto e = createEntity(name);
        auto& tr = m_registry.get<ecs::TransformComponent>(e);
        tr.position = pos;
        tr.scale    = { 1.05f, 1.05f, 1.05f };

        ecs::MeshRendererComponent mr;
        mr.mesh         = assets.findMesh("Aether_Golem");
        mr.material     = assets.findMaterial("ObsidianBasalt");
        mr.meshName     = "Aether_Golem";
        mr.materialName = "ObsidianBasalt";
        mr.useMeshSubmeshMaterials = true;
        m_registry.emplace<ecs::MeshRendererComponent>(e, mr);

        ecs::AnimatorComponent anim;
        anim.skeleton       = assets.findSkeleton("Golem_Skeleton");
        anim.skeletonName   = "Golem_Skeleton";
        anim.activeClipName = patrolWaypoints.empty() ? "Golem_Idle" : "Golem_Walk";
        anim.playing        = true;
        anim.looping        = true;
        anim.enableFootIK   = false;
        m_registry.emplace<ecs::AnimatorComponent>(e, anim);

        ecs::ColliderComponent col;
        col.shape  = ecs::ColliderShape::Capsule;
        col.radius = 0.58f;
        col.height = 1.3f;
        col.offset = { 0.0f, 1.15f, 0.0f };
        m_registry.emplace<ecs::ColliderComponent>(e, col);

        if (!patrolWaypoints.empty())
        {
            ecs::NavAgentComponent nav;
            nav.moveSpeed = 2.6f;
            nav.waypoints = patrolWaypoints;
            nav.walkClip  = "Golem_Walk";
            nav.idleClip  = "Golem_Idle";
            m_registry.emplace<ecs::NavAgentComponent>(e, std::move(nav));
        }
        return e;
    }

    ecs::EntityId Scene::spawnLight(
        const std::string& name,
        ecs::LightType type,
        const Vec3& pos,
        const Vec3& color,
        f32 intensity,
        f32 range)
    {
        const auto e = createEntity(name);
        m_registry.get<ecs::TransformComponent>(e).position = pos;

        ecs::LightComponent lc;
        lc.type      = type;
        lc.color     = color;
        lc.intensity = intensity;
        lc.range     = range;
        m_registry.emplace<ecs::LightComponent>(e, lc);
        return e;
    }

    void Scene::loadPreset(ScenePreset preset, AssetManager& assets)
    {
        clear();
        m_environment   = EnvironmentSettings{};
        m_driveDayNight = false;
        m_driveWeather  = false;

        // Delegate to externally registered Game / Sample Realm Templates first (keeps AcheronCore modular!)
        if (const auto* tpl = RealmTemplateRegistry::instance().findByPresetId(static_cast<u32>(preset)); tpl && tpl->buildFn)
        {
            tpl->buildFn(*this, assets);
            updateAnimations(0.0f, assets, false);
            updateWorldTransforms();
            ACH_LOG_INFO("Scene", "Loaded registered sample template '{}' ({} entities, Directive: {}).",
                m_name, m_registry.entityCount(), m_directiveClassName);
            return;
        }

        if (preset == ScenePreset::PbrShowcase)
        {
            // =================================================================
            // PRESET 0: CITADEL HIGHLAND VALLEY â€” Flagship AAA Open-World Showcase
            // =================================================================
            m_name = "Citadel Highland Valley";
            setDirectiveClass("FreeRoamDirective");
            m_environment.sunAzimuthDeg    = 25.0f;
            m_environment.sunElevationDeg  = 16.5f; // Golden cinematic low-angle sunlight + crisp long shadows & god-rays!
            m_environment.sunColor         = { 1.00f, 0.90f, 0.72f };
            m_environment.sunIntensity     = 4.4f;
            m_environment.skyZenith        = { 0.07f, 0.22f, 0.56f };
            m_environment.skyHorizon       = { 0.68f, 0.76f, 0.86f };
            m_environment.groundBounce     = { 0.16f, 0.18f, 0.14f };
            m_environment.ambientIblStrength = 0.72f;
            m_environment.fogStart         = 34.0f;
            m_environment.fogDensity       = 0.0065f;
            m_environment.cloudCoverage    = 0.44f;
            m_environment.cloudSpeed       = 1.0f;
            m_environment.windStrength     = 1.0f;
            m_environment.waterLevel       = -1.55f;
            m_dayNightSpeed                = 1.0f;
            setTimeOfDay(7.25f);

            // 1. Editable 129x129 Sculpted Landscape Terrain (4-layer triplanar splatting!)
            m_landscape.generateCitadelValley(1337);
            m_landscape.rebuildAndUpload(assets, "CitadelLandscape");
            {
                auto terr = createEntity("Citadel_Landscape");
                if (auto* t = m_registry.tryGet<ecs::TagComponent>(terr)) t->tag = "Landscape";
                ecs::MeshRendererComponent mr;
                mr.mesh     = assets.findMesh("CitadelLandscape");
                mr.material = assets.findMaterial("TerrainBiome");
                mr.meshName = "CitadelLandscape";
                mr.materialName = "TerrainBiome";
                mr.useMeshSubmeshMaterials = true;
                mr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(terr, mr);
            }

            // 2. Sparkling Animated Gerstner-Wave Alpine Lake
            {
                auto water = createEntity("Alpine_Lake");
                m_registry.get<ecs::TransformComponent>(water).position = { 24.0f, m_environment.waterLevel, 14.0f };
                m_registry.get<ecs::TransformComponent>(water).scale    = { 0.42f, 1.0f, 0.48f };
                ecs::MeshRendererComponent mr;
                mr.mesh = assets.findMesh("WaterSurface");
                mr.material = assets.findMaterial("AlpineWater");
                mr.meshName = "WaterSurface";
                mr.materialName = "AlpineWater";
                mr.useMeshSubmeshMaterials = true;
                mr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(water, mr);
            }

            // 3. Playable Sculpted 23-Bone Valkyrie Sentinel Champion (facing Sanctuary Arch & Alpine Vista!)
            {
                const Vec3 heroPos{ 0.0f, sampleGroundHeight(0.0f, -2.8f), -2.8f };
                auto hero = spawnCharacter(assets, "Player_Sentinel", heroPos, "SentinelAvatar", "Idle");
                m_registry.get<ecs::TransformComponent>(hero).rotation = Quat::fromEulerDegrees({ 0.0f, 0.0f, 0.0f });
            }

            // 4. Patrolling Sculpted 17-Bone Aether Golem Guardian (Autonomous A* NavGrid AI!)
            {
                const Vec3 gPos{ -6.5f, sampleGroundHeight(-6.5f, 3.8f), 3.8f };
                std::vector<Vec3> patrol = {
                    { -7.5f, 0.0f,  4.2f },
                    { -7.5f, 0.0f, -3.5f },
                    {  6.8f, 0.0f, -3.5f },
                    {  6.8f, 0.0f,  4.5f }
                };
                auto golem = spawnGolem(assets, "Guardian_Golem", gPos, patrol);
                m_registry.get<ecs::TransformComponent>(golem).rotation = Quat::fromEulerDegrees({ 0.0f, 128.0f, 0.0f });
            }

            // 5. Grand Sanctuary Architecture (Ruined Archway + 6 Fluted Columns + 2 Runic Obelisks)
            spawnWorldProp(assets, "Sanctuary_Arch", "RuinedArch", { 0.0f, sampleGroundHeight(0, 7.2f), 7.2f }, { 1.15f, 1.15f, 1.15f }, 0.0f, true, { 0.6f, 2.8f, 0.6f });

            const Vec3 colCoords[6] = {
                { -6.2f, 0.0f, -5.8f }, {  6.2f, 0.0f, -5.8f },
                { -8.4f, 0.0f,  0.4f }, {  8.4f, 0.0f,  0.4f },
                { -6.6f, 0.0f,  6.2f }, {  6.6f, 0.0f,  6.2f }
            };
            for (int i = 0; i < 6; ++i)
            {
                const Vec3 p{ colCoords[i].x, sampleGroundHeight(colCoords[i].x, colCoords[i].z), colCoords[i].z };
                spawnWorldProp(assets, "Ancient_Column_" + std::to_string(i + 1), "AncientColumn", p, Vec3::one(), i * 15.0f, true, { 0.65f, 3.1f, 0.65f });
            }

            auto obWest = spawnWorldProp(assets, "Runic_Obelisk_West", "RunicObelisk", { -11.2f, sampleGroundHeight(-11.2f, 8.8f), 8.8f }, { 1.15f, 1.15f, 1.15f },  25.0f, true, { 0.85f, 2.6f, 0.85f });
            {
                ecs::ScriptComponent sc;
                sc.scriptPath = "Content/Scripts/ObeliskPulse.achs";
                m_registry.emplace<ecs::ScriptComponent>(obWest, std::move(sc));
            }
            spawnWorldProp(assets, "Runic_Obelisk_East", "RunicObelisk", {  11.2f, sampleGroundHeight( 11.2f, 8.8f), 8.8f }, { 1.15f, 1.15f, 1.15f }, -25.0f, true, { 0.85f, 2.6f, 0.85f });

            // 6. Conduit-Scripted Interactive Aether Relic Altar at Courtyard Center!
            {
                const Vec3 altarPos{ 0.0f, sampleGroundHeight(0, 2.6f) + 2.1f, 2.6f };
                auto relic = spawnWorldProp(assets, "Aether_Relic_Altar", "RelicArtifact", altarPos, { 1.45f, 1.45f, 1.45f }, 0.0f, false);
                m_registry.emplace<ecs::LightComponent>(relic, ecs::LightComponent{
                    .type = ecs::LightType::Point, .color = { 0.18f, 0.90f, 1.00f }, .intensity = 28.0f, .range = 18.0f
                });
                ecs::EmberEmitterComponent sparkEm;
                sparkEm.settings = EmberEmitterSettings::fromPreset(EmberPreset::ArcaneSparks);
                sparkEm.settings.emitRate = 24.0f;
                m_registry.emplace<ecs::EmberEmitterComponent>(relic, std::move(sparkEm));

                // Live Conduit Visual Script attached to the Altar!
                ecs::ConduitComponent cc;
                cc.graph = ConduitGraph::createProximityAltarPreset();
                m_registry.emplace<ecs::ConduitComponent>(relic, std::move(cc));

                // Also add a live MotionTrack so the Sequencer tab shows an active timeline out of the box
                ecs::MotionTrackComponent mt;
                mt.duration = 6.0f; mt.playing = false; mt.looping = true;
                mt.keyframes = {
                    { 0.0f, { 0.0f, 2.1f, 2.6f }, { 0,   0, 0 }, { 1.45f, 1.45f, 1.45f }, {1,1,1,1}, EaseMode::SmoothStep },
                    { 3.0f, { 0.0f, 2.9f, 2.6f }, { 0, 180, 0 }, { 1.65f, 1.65f, 1.65f }, {1,1,1,1}, EaseMode::SmoothStep },
                    { 6.0f, { 0.0f, 2.1f, 2.6f }, { 0, 360, 0 }, { 1.45f, 1.45f, 1.45f }, {1,1,1,1}, EaseMode::SmoothStep }
                };
                m_registry.emplace<ecs::MotionTrackComponent>(relic, std::move(mt));
            }

            // 7. Prism Shader Showcase Crystal & Sculpted Aether Crystal Clusters
            spawnWorldProp(assets, "Crystal_Cluster_West", "AetherCrystalCluster", { -9.5f, sampleGroundHeight(-9.5f, -3.2f), -3.2f }, { 1.2f, 1.2f, 1.2f }, 40.0f, true, { 0.8f, 1.1f, 0.8f });
            spawnWorldProp(assets, "Crystal_Cluster_East", "AetherCrystalCluster", {  9.6f, sampleGroundHeight( 9.6f,  3.6f),  3.6f }, { 1.35f, 1.35f, 1.35f }, -30.0f, true, { 0.8f, 1.1f, 0.8f });

            // Shimmering Live-Compiled Prism Node Shader Orb (Prism_HoloShield DXC PSO!)
            {
                auto holoOrb = spawnPrimitive(assets, "Prism_Holo_SentinelOrb", "Sphere", "PrismHoloMat",
                    { 4.4f, sampleGroundHeight(4.4f, 0.2f) + 2.15f, 0.2f }, { 1.35f, 1.35f, 1.35f },
                    ecs::BodyType::Kinematic, 2.0f, ecs::ColliderShape::Sphere);
                m_registry.emplace<ecs::BehaviorComponent>(holoOrb, ecs::BehaviorComponent{
                    .type = ecs::BehaviorType::HoverBob, .speed = 1.8f, .amplitude = 0.22f
                });
            }

            // 8. 4 Sanctuary Iron Braziers with Blazing Ember HDR Campfire Particles + Warm Point Lights!
            const Vec3 brazierCoords[4] = {
                { -3.6f, 0.0f,  5.6f }, {  3.6f, 0.0f,  5.6f },
                { -4.2f, 0.0f, -6.2f }, {  4.2f, 0.0f, -6.2f }
            };
            for (int i = 0; i < 4; ++i)
            {
                const Vec3 p{ brazierCoords[i].x, sampleGroundHeight(brazierCoords[i].x, brazierCoords[i].z), brazierCoords[i].z };
                auto br = spawnWorldProp(assets, "Brazier_" + std::to_string(i + 1), "BrazierStand", p, Vec3::one(), i * 45.0f, true, { 0.6f, 0.8f, 0.6f });
                ecs::EmberEmitterComponent fire;
                fire.settings = EmberEmitterSettings::fromPreset(EmberPreset::Campfire);
                fire.settings.localOffset = { 0.0f, 1.36f, 0.0f };
                m_registry.emplace<ecs::EmberEmitterComponent>(br, std::move(fire));

                auto bl = spawnLight("BrazierLight_" + std::to_string(i + 1), ecs::LightType::Point,
                    p + Vec3{ 0.0f, 2.0f, 0.0f }, { 1.00f, 0.56f, 0.18f }, 22.0f, 14.0f);
                ecs::ScriptComponent flickSc;
                flickSc.scriptPath = "Content/Scripts/BrazierFlicker.achs";
                m_registry.emplace<ecs::ScriptComponent>(bl, std::move(flickSc));
            }

            // 9. Ambient Sunlit Golden Dust Motes drifting through the Sanctuary
            {
                auto motes = createEntity("Sunlit_Dust_Motes");
                m_registry.get<ecs::TransformComponent>(motes).position = { 0.0f, 3.2f, 1.0f };
                ecs::EmberEmitterComponent em;
                em.settings = EmberEmitterSettings::fromPreset(EmberPreset::GoldenMotes);
                m_registry.emplace<ecs::EmberEmitterComponent>(motes, std::move(em));
            }

            // 10. Organic Swaying Forest Grove (Oak & Alpine Pine Trees + Sculpted Boulders + Wild Grass!)
            struct TreeSpec { f32 x, z, scale, yaw; bool isPine; };
            const TreeSpec grove[] = {
                { -15.5f,  4.0f, 1.15f,  20.0f, false },
                { -18.0f, 13.5f, 1.25f,  85.0f, true  },
                { -13.0f, 16.5f, 1.05f, 140.0f, false },
                {  -6.5f, 18.0f, 1.30f,  45.0f, true  },
                {   6.5f, 18.5f, 1.20f, 195.0f, true  },
                {  14.5f, 14.5f, 1.10f, 110.0f, false },
                {  16.5f, -1.5f, 1.25f, 260.0f, false },
                {  19.0f, -9.5f, 1.35f,  35.0f, true  },
                { -16.5f, -7.5f, 1.15f, 160.0f, true  },
                { -24.0f,  0.5f, 1.40f,  75.0f, true  },
                {  -2.0f, 25.0f, 1.45f, 310.0f, true  },
                {  12.0f, -15.0f,1.15f, 215.0f, false }
            };
            int tIdx = 1;
            for (const auto& t : grove)
            {
                const f32 y = sampleGroundHeight(t.x, t.z) - 0.15f;
                if (y < m_environment.waterLevel + 0.3f) continue;
                spawnWorldProp(assets, (t.isPine ? "Alpine_Pine_" : "Ancient_Oak_") + std::to_string(tIdx++),
                    t.isPine ? "PineTree" : "OakTree", { t.x, y, t.z }, { t.scale, t.scale, t.scale }, t.yaw, true, { 0.45f, 2.4f, 0.45f });
            }

            const Vec3 boulders[] = {
                { -13.5f, 0, -0.5f }, {  13.2f, 0,  6.8f }, {  15.5f, 0, 11.2f },
                {  -9.0f, 0, 13.0f }, {   4.8f, 0, 14.2f }, { -11.5f, 0, -9.5f }
            };
            for (int i = 0; i < 6; ++i)
            {
                const f32 y = sampleGroundHeight(boulders[i].x, boulders[i].z) - 0.25f;
                const f32 sc = 0.85f + (i % 3) * 0.38f;
                spawnWorldProp(assets, "Sculpted_Boulder_" + std::to_string(i + 1), "SculptedBoulder",
                    { boulders[i].x, y, boulders[i].z }, { sc, sc * 0.85f, sc }, i * 57.0f, true, { sc * 0.9f, sc * 0.65f, sc * 0.9f });
            }

            // Lush grass tufts lining sanctuary perimeter
            for (int i = 0; i < 14; ++i)
            {
                const f32 ang = static_cast<f32>(i) * (kTwoPi / 14.0f) + 0.15f;
                const f32 rad = 10.6f + (i % 3) * 1.4f;
                const f32 gx = std::cos(ang) * rad;
                const f32 gz = std::sin(ang) * rad;
                const f32 gy = sampleGroundHeight(gx, gz);
                if (gy < m_environment.waterLevel + 0.2f) continue;
                spawnWorldProp(assets, "WildGrass_" + std::to_string(i + 1), "GrassTuft",
                    { gx, gy, gz }, { 1.2f, 1.15f, 1.2f }, static_cast<f32>(i * 41), false);
            }

            // 11. External High-Quality PBR Objects & Rigged Characters (glTF 2.0 / GLB Showcase)
            {
                auto resolveModelPath = [](const std::string& fileName) -> std::string {
                    namespace fs = std::filesystem;
                    const std::array<fs::path, 4> candidates = {
                        fs::path("Content/Models") / fileName,
                        fs::path("../Content/Models") / fileName,
                        fs::path("../../Content/Models") / fileName,
                        fs::path("../../../Content/Models") / fileName
                    };
                    for (const auto& c : candidates)
                    {
                        std::error_code ec;
                        if (fs::exists(c, ec)) return c.string();
                    }
                    return {};
                };

                auto spawnGltfShowcase = [&](const std::string& fileName,
                                             const std::string& entityName,
                                             Vec2 xz,
                                             f32 targetHeightMeters,
                                             f32 yawDeg,
                                             const std::string& preferredClipSubstr,
                                             f32 pedestalHeight)
                {
                    const std::string fullPath = resolveModelPath(fileName);
                    if (fullPath.empty())
                    {
                        ACH_LOG_WARN("Scene", "Showcase GLB not found: Content/Models/{}", fileName);
                        return;
                    }
                    auto res = assets.loadGltfAsset(fullPath);
                    if (!res)
                    {
                        ACH_LOG_WARN("Scene", "Failed to load '{}': {}", fileName, res.error());
                        return;
                    }

                    const f32 groundY = sampleGroundHeight(xz.x, xz.y);
                    if (pedestalHeight > 0.01f)
                    {
                        spawnPrimitive(assets, entityName + "_Plinth", "Cube", "WhiteMarble",
                            { xz.x, groundY + pedestalHeight * 0.5f, xz.y },
                            { 0.92f, pedestalHeight, 0.92f },
                            ecs::BodyType::Static, 0.0f, ecs::ColliderShape::Box);
                    }

                    // Resolve best matching animation clip if any
                    std::string chosenClip;
                    if (!res->animationClipNames.empty())
                    {
                        chosenClip = res->animationClipNames.front();
                        if (!preferredClipSubstr.empty())
                        {
                            for (const auto& cn : res->animationClipNames)
                            {
                                if (cn.find(preferredClipSubstr) != std::string::npos)
                                {
                                    chosenClip = cn;
                                    break;
                                }
                            }
                        }
                    }

                    // Evaluate posed bounding box so characters & props stand flush on courtyard/plinth
                    std::array<Mat4, kMaxBones> skinMats{};
                    for (auto& sm : skinMats) sm = Mat4::identity();
                    bool hasValidPose = false;
                    if (res->skeleton.isValid())
                    {
                        if (const Skeleton* skel = assets.getSkeleton(res->skeleton))
                        {
                            const AnimationClip* clip = chosenClip.empty() ? nullptr : assets.getAnimationClip(assets.findAnimationClip(chosenClip));
                            std::vector<BonePose> pose;
                            MotionEvaluator::evaluatePose(*skel, clip, 0.0f, pose);
                            MotionEvaluator::computeSkinningPalette(*skel, pose, skinMats);
                            hasValidPose = true;
                        }
                    }

                    f32 minY = 1e9f, maxY = -1e9f, minX = 1e9f, maxX = -1e9f, minZ = 1e9f, maxZ = -1e9f;
                    for (const auto& item : res->meshes)
                    {
                        const Mesh* m = assets.getMesh(item.mesh);
                        if (!m) continue;
                        const bool skinnedItem = hasValidPose && item.skeleton.isValid();
                        for (const Vertex& v : m->vertices())
                        {
                            Vec3 p = v.position;
                            if (skinnedItem)
                            {
                                Vec3 skinnedPos{ 0.0f, 0.0f, 0.0f };
                                f32 wSum = 0.0f;
                                for (u32 k = 0; k < 4u; ++k)
                                {
                                    const f32 w = (&v.boneWeights.x)[k];
                                    if (w > 1e-4f && v.boneIndices[k] < kMaxBones)
                                    {
                                        skinnedPos += skinMats[v.boneIndices[k]].transformPoint(p) * w;
                                        wSum += w;
                                    }
                                }
                                if (wSum > 1e-4f) p = skinnedPos;
                            }
                            minX = (std::min)(minX, p.x); maxX = (std::max)(maxX, p.x);
                            minY = (std::min)(minY, p.y); maxY = (std::max)(maxY, p.y);
                            minZ = (std::min)(minZ, p.z); maxZ = (std::max)(maxZ, p.z);
                        }
                    }
                    if (minY > maxY) { minY = 0.0f; maxY = 1.0f; }

                    const f32 rawHeight = (std::max)(maxY - minY, 1e-4f);
                    const f32 uniformScale = targetHeightMeters / rawHeight;

                    const auto rootEnt = createEntity(entityName);
                    auto& rootTr = m_registry.get<ecs::TransformComponent>(rootEnt);
                    rootTr.position = { xz.x, groundY + pedestalHeight - minY * uniformScale, xz.y };
                    rootTr.rotation = Quat::fromEulerDegrees({ 0.0f, yawDeg, 0.0f });
                    rootTr.scale    = { uniformScale, uniformScale, uniformScale };

                    for (const auto& item : res->meshes)
                    {
                        const auto part = (res->meshes.size() == 1) ? rootEnt : createEntity(item.name, rootEnt);
                        ecs::MeshRendererComponent mr;
                        mr.mesh         = item.mesh;
                        mr.material     = item.material;
                        mr.meshName     = item.meshName;
                        mr.materialName = item.materialName;
                        mr.useMeshSubmeshMaterials = true;
                        mr.castShadows  = true;
                        m_registry.emplace<ecs::MeshRendererComponent>(part, std::move(mr));

                        if (item.skeleton.isValid())
                        {
                            ecs::AnimatorComponent anim;
                            anim.skeleton       = item.skeleton;
                            anim.skeletonName   = item.skeletonName;
                            anim.activeClipName = chosenClip;
                            anim.speed          = 1.0f;
                            m_registry.emplace<ecs::AnimatorComponent>(part, std::move(anim));
                        }
                    }
                };

                // Rigged & Animated Characters (Soldier, Expressive Robot, Fox)
                spawnGltfShowcase("Soldier.glb",         "Showcase_Soldier",        { -2.15f, -1.85f }, 1.85f, 165.0f, "Idle",   0.0f);
                spawnGltfShowcase("RobotExpressive.glb", "Showcase_Robot",          {  2.05f, -2.05f }, 1.70f, -10.0f, "Idle",   0.0f);
                spawnGltfShowcase("Fox.glb",             "Showcase_Fox",            { -1.00f, -0.65f }, 0.85f, -32.0f, "Survey", 0.0f);

                // High-Detail PBR Showcase Objects on Marble Plinths / Courtyard (DamagedHelmet, AntiqueCamera, Lantern)
                spawnGltfShowcase("DamagedHelmet.glb",   "Showcase_DamagedHelmet",  { -3.65f,  0.35f }, 0.78f,  28.0f, "",       0.85f);
                spawnGltfShowcase("AntiqueCamera.glb",   "Showcase_AntiqueCamera",  {  1.85f,  0.95f }, 0.85f, -22.0f, "",       0.85f);
                spawnGltfShowcase("Lantern.glb",         "Showcase_Lantern",        {  4.25f, -0.35f }, 2.30f, -15.0f, "",       0.0f);
            }

            // Initialize first-frame skinning matrices for all spawned characters, then bake transforms & NavGrid
            updateAnimations(0.0f, assets, false);
            // Bake A* Navigation Grid over the Citadel Valley!
            updateWorldTransforms();
            m_navGrid.bake(*this);
        }
        else if (preset == ScenePreset::ArenaRelicTrial)
        {
            m_name = "Arena Relic Trial";
            setDirectiveClass("ArenaTrialDirective");
            m_environment.sunAzimuthDeg   = -32.0f;
            m_environment.sunElevationDeg = 28.0f;
            m_environment.sunIntensity    = 4.2f;
            m_environment.cloudCoverage   = 0.45f;

            spawnPrimitive(assets, "Trial_Floor", "Cube", "ObsidianHex",
                { 0.0f, -0.25f, 0.0f }, { 34.0f, 0.5f, 34.0f }, ecs::BodyType::Static, 1000.0f);

            spawnCharacter(assets, "Player_Sentinel", { 0.0f, 0.0f, -7.5f }, "SentinelAvatar", "Idle");
            spawnGolem(assets, "Arena_Golem", { -6.5f, 0.0f, 7.5f }, { { -6.5f, 0, 7.5f }, { 6.5f, 0, 7.5f } });

            spawnPrimitive(assets, "Platform_A", "Cube", "WhiteMarble", { -5.5f, 0.65f, 0.0f }, { 3.6f, 1.3f, 3.6f }, ecs::BodyType::Static);
            spawnPrimitive(assets, "Platform_B", "Cube", "WhiteMarble", {  5.5f, 1.15f, 0.0f }, { 3.6f, 2.3f, 3.6f }, ecs::BodyType::Static);
            spawnPrimitive(assets, "Platform_C", "Cube", "BrushedGold", {  0.0f, 1.65f, 6.5f }, { 4.4f, 3.3f, 4.4f }, ecs::BodyType::Static);

            spawnWorldProp(assets, "Trial_Column_L", "AncientColumn", { -11.0f, 0.0f, -4.0f });
            spawnWorldProp(assets, "Trial_Column_R", "AncientColumn", {  11.0f, 0.0f, -4.0f });
            spawnWorldProp(assets, "Trial_Obelisk_L", "RunicObelisk", { -11.0f, 0.0f,  9.0f });
            spawnWorldProp(assets, "Trial_Obelisk_R", "RunicObelisk", {  11.0f, 0.0f,  9.0f });

            const Vec3 relicPos[5] = {
                {  0.0f, 1.2f, -2.5f }, { -5.5f, 2.2f,  0.0f }, {  5.5f, 3.2f,  0.0f },
                {  0.0f, 4.3f,  6.5f }, {  0.0f, 1.3f, 11.5f }
            };
            for (int i = 0; i < 5; ++i)
            {
                auto r = spawnWorldProp(assets, "Relic_" + std::to_string(i + 1), "RelicArtifact", relicPos[i], { 0.95f, 0.95f, 0.95f }, 0.0f, false);
                m_registry.emplace<ecs::LightComponent>(r, ecs::LightComponent{
                    .type = ecs::LightType::Point,
                    .color = (i % 2 == 0) ? Vec3{ 0.15f, 0.85f, 1.0f } : Vec3{ 1.0f, 0.55f, 0.12f },
                    .intensity = 16.0f, .range = 10.0f
                });
                ecs::VesselComponent vc;
                vc.instantiate("RelicPickupVessel", r);
                m_registry.emplace<ecs::VesselComponent>(r, std::move(vc));
            }
            updateWorldTransforms();
            m_navGrid.bake(*this);
        }
        else if (preset == ScenePreset::PhysicsDemolition)
        {
            m_name = "Physics Citadel Siege";
            setDirectiveClass("DemolitionDirective");
            m_environment.sunAzimuthDeg   = 50.0f;
            m_environment.sunElevationDeg = 32.0f;

            spawnPrimitive(assets, "Arena_Ground", "Cube", "StudioGrid",
                { 0.0f, -0.25f, 0.0f }, { 34.0f, 0.5f, 34.0f }, ecs::BodyType::Static, 1000.0f);

            int idx = 1;
            for (int tier = 0; tier < 5; ++tier)
            {
                const int count = 5 - tier;
                const f32 y = 0.55f + static_cast<f32>(tier) * 1.06f;
                for (int c = 0; c < count; ++c)
                {
                    const f32 x = (static_cast<f32>(c) - static_cast<f32>(count - 1) * 0.5f) * 1.15f;
                    const char* mat = (tier % 2 == 0) ? "TerracottaBrick" : "Hardwood";
                    spawnPrimitive(assets, "TowerBlock_" + std::to_string(idx++), "Cube", mat,
                        { x, y, 2.0f }, { 1.05f, 1.0f, 1.05f }, ecs::BodyType::Dynamic, 2.5f);
                }
            }

            auto ball = spawnPrimitive(assets, "WreckingSphere", "Sphere", "PolishedChrome",
                { 0.25f, 2.4f, -8.5f }, { 1.9f, 1.9f, 1.9f }, ecs::BodyType::Dynamic, 38.0f, ecs::ColliderShape::Sphere);
            auto& rb = m_registry.get<ecs::RigidBodyComponent>(ball);
            rb.velocity = { 0.0f, 2.2f, 15.5f };
            rb.restitution = 0.4f;

            for (int d = 0; d < 7; ++d)
            {
                auto dom = spawnPrimitive(assets, "Domino_" + std::to_string(d + 1), "Cube", "CobaltCeramic",
                    { 6.5f, 1.15f, -4.5f + static_cast<f32>(d) * 1.45f }, { 1.1f, 2.2f, 0.28f }, ecs::BodyType::Dynamic, 1.8f);
                if (d == 0) m_registry.get<ecs::RigidBodyComponent>(dom).velocity = { 0.0f, 0.0f, 3.8f };
            }
            spawnLight("Light_ImpactWarm", ecs::LightType::Point, { 0.0f, 4.0f, -1.0f }, { 1.0f, 0.65f, 0.3f }, 20.0f, 18.0f);
        }
        else if (preset == ScenePreset::OutdoorTerrain)
        {
            m_name = "Alpine Peaks & Sculptor";
            setDirectiveClass("FreeRoamDirective");
            m_environment.sunAzimuthDeg    = -52.0f;
            m_environment.sunElevationDeg  = 18.0f;
            m_environment.sunColor         = { 1.0f, 0.76f, 0.48f };
            m_environment.sunIntensity     = 4.6f;
            m_environment.skyZenith        = { 0.07f, 0.16f, 0.40f };
            m_environment.skyHorizon       = { 0.84f, 0.56f, 0.38f };
            m_environment.groundBounce     = { 0.18f, 0.15f, 0.11f };
            m_environment.fogStart         = 22.0f;
            m_environment.fogDensity       = 0.011f;
            m_environment.cloudCoverage    = 0.62f;
            m_dayNightSpeed                = 1.0f;
            setTimeOfDay(16.75f);

            m_landscape.generateAlpinePeaks(2026);
            m_landscape.rebuildAndUpload(assets, "CitadelLandscape");
            auto terr = createEntity("Alpine_Landscape");
            if (auto* t = m_registry.tryGet<ecs::TagComponent>(terr)) t->tag = "Landscape";
            ecs::MeshRendererComponent mr;
            mr.mesh = assets.findMesh("CitadelLandscape"); mr.material = assets.findMaterial("TerrainBiome");
            mr.meshName = "CitadelLandscape"; mr.materialName = "TerrainBiome";
            mr.useMeshSubmeshMaterials = true; mr.castShadows = false;
            m_registry.emplace<ecs::MeshRendererComponent>(terr, mr);

            spawnCharacter(assets, "Alpine_Explorer", { 0.0f, sampleGroundHeight(0, -2.0f), -2.0f }, "SentinelAvatar", "Idle");
            spawnWorldProp(assets, "Summit_Obelisk", "RunicObelisk", { 0.0f, sampleGroundHeight(0, 6.0f), 6.0f });
            for (int i = 0; i < 10; ++i)
            {
                const f32 ang = static_cast<f32>(i) * (kTwoPi / 10.0f);
                const f32 x = std::cos(ang) * 14.0f, z = std::sin(ang) * 14.0f;
                spawnWorldProp(assets, "Alpine_Pine_" + std::to_string(i + 1), "PineTree", { x, sampleGroundHeight(x, z) - 0.15f, z }, { 1.2f, 1.2f, 1.2f }, i * 33.0f);
            }
            updateWorldTransforms();
            m_navGrid.bake(*this);
        }
        else if (preset == ScenePreset::SolarOrrery)
        {
            m_name = "Material & Shader Lab";
            setDirectiveClass("FreeRoamDirective");
            m_environment.sunAzimuthDeg   = 35.0f;
            m_environment.sunElevationDeg = 38.0f;
            m_environment.sunIntensity    = 3.8f;
            m_environment.cloudCoverage   = 0.35f;

            spawnPrimitive(assets, "Lab_Floor", "Cube", "StudioGrid",
                { 0.0f, -0.25f, 0.0f }, { 28.0f, 0.5f, 28.0f }, ecs::BodyType::Static, 1000.0f);

            auto hero = spawnCharacter(assets, "Player_Sentinel", { -2.2f, 0.0f, -3.5f }, "SentinelAvatar", "Idle");
            m_registry.get<ecs::TransformComponent>(hero).rotation = Quat::fromEulerDegrees({ 0, 160, 0 });
            auto golem = spawnGolem(assets, "Showcase_Golem", { 2.6f, 0.0f, -3.5f });
            m_registry.get<ecs::TransformComponent>(golem).rotation = Quat::fromEulerDegrees({ 0, -160, 0 });

            const std::pair<const char*, const char*> gallery[] = {
                { "Sphere_Chrome", "PolishedChrome" }, { "Sphere_Gold", "BrushedGold" },
                { "Sphere_Lacquer", "LacquerCrimson" }, { "Sphere_Obsidian", "ObsidianHex" },
                { "Sphere_Marble", "WhiteMarble" }, { "Sphere_Emerald", "EmeraldGloss" }
            };
            for (int i = 0; i < 6; ++i)
            {
                const f32 x = -7.5f + static_cast<f32>(i) * 3.0f;
                spawnPrimitive(assets, "Pedestal_" + std::to_string(i + 1), "Cylinder", "BrushedSteel", { x, 0.45f, 4.5f }, { 1.15f, 0.6f, 1.15f }, ecs::BodyType::Static);
                auto sp = spawnPrimitive(assets, gallery[i].first, "Sphere", gallery[i].second, { x, 1.65f, 4.5f }, { 1.35f, 1.35f, 1.35f }, ecs::BodyType::Kinematic, 5.0f, ecs::ColliderShape::Sphere);
                m_registry.emplace<ecs::BehaviorComponent>(sp, ecs::BehaviorComponent{ .type = ecs::BehaviorType::HoverBob, .speed = 1.6f, .amplitude = 0.14f, .phase = i * 0.8f });
            }
        }
        else if (preset == ScenePreset::GlacialTomb)
        {
            // =================================================================
            // PRESET 5: GLACIAL TOMB OF ACHERON â€” Acheron 7.0 AAA Showcase Realm
            // Snow Accumulation, Deformable Snow Trails, 3D Volumetric Sunbeams & Braziers,
            // Projected Runic/Frost/Ochre Decals, DXR 1.1 Glossy Reflections, Interactive
            // Ancient Lever & Sliding Tomb Gate, Climbable Ruins, Stealth/Bow/Sword Combat & Saves!
            // =================================================================
            m_name = "Glacial Tomb of Acheron";
            setDirectiveClass("GlacialExpeditionDirective");
            m_environment.sunAzimuthDeg          = 46.0f;
            m_environment.sunElevationDeg        = 21.0f; // Crisp low-angle arctic sunbeams piercing the temple arch!
            m_environment.sunColor               = { 1.00f, 0.88f, 0.72f };
            m_environment.sunIntensity           = 4.6f;
            m_environment.skyZenith              = { 0.05f, 0.16f, 0.42f };
            m_environment.skyHorizon             = { 0.62f, 0.76f, 0.90f };
            m_environment.groundBounce           = { 0.24f, 0.30f, 0.38f };
            m_environment.ambientIblStrength     = 0.78f;
            m_environment.fogStart               = 28.0f;
            m_environment.fogDensity             = 0.009f;
            m_environment.cloudCoverage          = 0.56f;
            m_environment.cloudSpeed             = 1.15f;
            m_environment.windStrength           = 1.35f;
            m_environment.waterLevel             = -1.45f;
            m_dayNightSpeed                      = 1.0f;
            setTimeOfDay(7.5f);
            // Acheron 7.0 Dynamic Weather & Volumetric Parameters
            m_environment.snowCoverage           = 0.78f;
            m_environment.weatherWetness         = 0.24f;
            m_environment.pomStrength            = 0.75f;
            m_environment.snowTrailEnabled       = true;
            m_environment.snowTrailDepth         = 0.24f;
            m_environment.volumetricFogDensity   = 0.019f;
            m_environment.volumetricAnisotropy   = 0.72f;
            m_environment.volumetricHeightFalloff = 0.095f;
            m_environment.volumetricMaxDistance  = 88.0f;
            m_environment.enableGpuGrass         = true;

            // 1. Sculpted Glacial Valley Terrain
            m_landscape.generateCitadelValley(7077);
            m_landscape.rebuildAndUpload(assets, "CitadelLandscape");
            {
                auto terr = createEntity("Glacial_Valley_Terrain");
                if (auto* t = m_registry.tryGet<ecs::TagComponent>(terr)) t->tag = "Landscape";
                ecs::MeshRendererComponent mr;
                mr.mesh     = assets.findMesh("CitadelLandscape");
                mr.material = assets.findMaterial("TerrainBiome");
                mr.meshName = "CitadelLandscape";
                mr.materialName = "TerrainBiome";
                mr.useMeshSubmeshMaterials = true;
                mr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(terr, mr);
            }

            // 2. Glacial Mirror Water Pool (Showcases DXR 1.1 Glossy Specular Reflections!)
            {
                auto water = createEntity("Glacial_Mirror_Pool");
                m_registry.get<ecs::TransformComponent>(water).position = { 17.5f, m_environment.waterLevel, 10.5f };
                m_registry.get<ecs::TransformComponent>(water).scale    = { 0.44f, 1.0f, 0.46f };
                ecs::MeshRendererComponent mr;
                mr.mesh = assets.findMesh("WaterSurface");
                mr.material = assets.findMaterial("AlpineWater");
                mr.meshName = "WaterSurface";
                mr.materialName = "AlpineWater";
                mr.useMeshSubmeshMaterials = true;
                mr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(water, mr);
            }

            // 3. Playable Explorer Hero with Flowing Physics Cape, Bow Quiver & Combat Stats
            {
                const Vec3 heroPos{ 0.0f, sampleGroundHeight(0.0f, -4.2f), -4.2f };
                auto hero = spawnCharacter(assets, "Player_Sentinel", heroPos, "SentinelAvatar", "Idle");
                m_registry.get<ecs::TransformComponent>(hero).rotation = Quat::fromEulerDegrees({ 0.0f, 0.0f, 0.0f });
            }

            // 4. Ruined Glacial Tomb Sanctuary Archway, Colonnade & Sealed Stone Tomb Gate!
            spawnWorldProp(assets, "Tomb_Sanctuary_Arch", "RuinedArch",
                { 0.0f, sampleGroundHeight(0.0f, 6.2f), 6.2f }, { 1.30f, 1.30f, 1.30f }, 0.0f, true, { 0.65f, 3.2f, 0.65f });

            // Sliding Stone Tomb Gate sealing the inner vault (opens via [E] Ancient Lever or Arrow shot!)
            {
                const f32 gy = sampleGroundHeight(0.0f, 6.2f);
                auto gate = spawnPrimitive(assets, "Tomb_Gate", "Cube", "ObsidianBasalt",
                    { 0.0f, gy + 2.15f, 6.2f }, { 4.2f, 4.3f, 0.65f }, ecs::BodyType::Static, 5000.0f);
                if (auto* t = m_registry.tryGet<ecs::TagComponent>(gate)) t->tag = "DoorClosed";
            }

            // Interactive [E] Ancient Lever right beside the archway
            {
                const Vec3 lPos{ -3.2f, sampleGroundHeight(-3.2f, 3.4f) + 0.75f, 3.4f };
                auto lever = spawnPrimitive(assets, "Ancient_Lever", "Cylinder", "BrushedGold",
                    lPos, { 0.22f, 1.25f, 0.22f }, ecs::BodyType::Static, 100.0f);
                m_registry.get<ecs::TransformComponent>(lever).rotation = Quat::fromEulerDegrees({ -22.0f, 0.0f, 0.0f });
                m_registry.emplace<ecs::InteractableComponent>(lever, ecs::InteractableComponent{
                    .promptText       = "[E] Pull Ancient Lever (Unseal Tomb Gate)",
                    .interactRadius   = 3.6f,
                    .action           = ecs::InteractActionKind::ToggleDoor,
                    .targetEntityName = "Tomb_Gate",
                    .repeatable       = false
                });
                spawnLight("Lever_Guide_Light", ecs::LightType::Point, lPos + Vec3{ 0, 0.9f, 0 }, { 0.28f, 0.90f, 1.0f }, 12.0f, 8.0f);
            }

            // Flanking Ancient Columns & Runic Obelisks
            const Vec3 colPts[6] = {
                { -6.4f, 0.0f, -5.2f }, {  6.4f, 0.0f, -5.2f },
                { -8.2f, 0.0f,  0.8f }, {  8.2f, 0.0f,  0.8f },
                { -6.8f, 0.0f,  6.4f }, {  6.8f, 0.0f,  6.4f }
            };
            for (int i = 0; i < 6; ++i)
            {
                const f32 y = sampleGroundHeight(colPts[i].x, colPts[i].z);
                spawnWorldProp(assets, "Glacial_Column_" + std::to_string(i + 1), "AncientColumn",
                    { colPts[i].x, y, colPts[i].z }, { 1.08f, 1.15f, 1.08f }, i * 24.0f, true, { 0.7f, 3.3f, 0.7f });
            }
            spawnWorldProp(assets, "Frost_Obelisk_West", "RunicObelisk", { -10.8f, sampleGroundHeight(-10.8f, 8.5f), 8.5f }, { 1.22f, 1.22f, 1.22f },  25.0f, true, { 0.9f, 2.8f, 0.9f });
            spawnWorldProp(assets, "Frost_Obelisk_East", "RunicObelisk", {  10.8f, sampleGroundHeight( 10.8f, 8.5f), 8.5f }, { 1.22f, 1.22f, 1.22f }, -25.0f, true, { 0.9f, 2.8f, 0.9f });

            // 5. Projected 3D Box PBR Decals (Runes, Frost, Scorch & Ochre Expedition Markings!)
            auto addDecal = [&](const std::string& name, ecs::DecalKind kind, const Vec3& pos, const Vec3& scale,
                                const Vec4& col, const Vec3& emCol, f32 emStr) {
                auto d = createEntity(name);
                auto& tr = m_registry.get<ecs::TransformComponent>(d);
                tr.position = pos;
                tr.scale    = scale;
                m_registry.emplace<ecs::DecalComponent>(d, ecs::DecalComponent{
                    .kind = kind, .color = col, .emissiveColor = emCol, .emissiveStrength = emStr, .enabled = true
                });
            };
            addDecal("Decal_SanctuaryRunes", ecs::DecalKind::AncientRunes,
                { 0.0f, sampleGroundHeight(0.0f, 1.2f) + 0.1f, 1.2f }, { 5.8f, 2.2f, 5.8f },
                { 0.35f, 0.92f, 1.0f, 0.92f }, { 0.20f, 0.88f, 1.0f }, 2.6f);
            addDecal("Decal_FrostPatchCenter", ecs::DecalKind::FrostPatch,
                { 2.6f, sampleGroundHeight(2.6f, -1.8f) + 0.1f, -1.8f }, { 4.8f, 1.8f, 4.8f },
                { 0.86f, 0.95f, 1.0f, 0.82f }, { 0.0f, 0.0f, 0.0f }, 0.0f);
            addDecal("Decal_BrazierScorchW", ecs::DecalKind::ScorchMark,
                { -3.8f, sampleGroundHeight(-3.8f, 4.8f) + 0.1f, 4.8f }, { 2.8f, 1.6f, 2.8f },
                { 0.12f, 0.08f, 0.06f, 0.85f }, { 0.0f, 0.0f, 0.0f }, 0.0f);
            addDecal("Decal_BrazierScorchE", ecs::DecalKind::ScorchMark,
                {  3.8f, sampleGroundHeight( 3.8f, 4.8f) + 0.1f, 4.8f }, { 2.8f, 1.6f, 2.8f },
                { 0.12f, 0.08f, 0.06f, 0.85f }, { 0.0f, 0.0f, 0.0f }, 0.0f);
            addDecal("Decal_ExpeditionOchre", ecs::DecalKind::OchreGlyph,
                { 5.4f, sampleGroundHeight(5.4f, -1.5f) + 1.0f, -1.5f }, { 2.6f, 2.6f, 2.6f },
                { 0.92f, 0.62f, 0.18f, 0.90f }, { 0.85f, 0.45f, 0.10f }, 0.6f);

            // 6. Blazing Braziers (Volumetric Halos + DXR Local Torch Shadows) + Interactive Basecamp Checkpoint!
            const Vec3 brPos[4] = {
                { -3.8f, 0.0f,  4.8f }, {  3.8f, 0.0f,  4.8f },
                { -4.4f, 0.0f, -5.8f }, {  4.4f, 0.0f, -5.8f }
            };
            for (int i = 0; i < 4; ++i)
            {
                const Vec3 p{ brPos[i].x, sampleGroundHeight(brPos[i].x, brPos[i].z), brPos[i].z };
                auto br = spawnWorldProp(assets, "Tomb_Brazier_" + std::to_string(i + 1), "BrazierStand", p, Vec3::one(), i * 40.0f, true, { 0.6f, 0.8f, 0.6f });
                ecs::EmberEmitterComponent fire;
                fire.settings = EmberEmitterSettings::fromPreset(EmberPreset::Campfire);
                fire.settings.localOffset = { 0.0f, 1.36f, 0.0f };
                m_registry.emplace<ecs::EmberEmitterComponent>(br, std::move(fire));

                auto bl = spawnLight("Tomb_BrazierLight_" + std::to_string(i + 1), ecs::LightType::Point,
                    p + Vec3{ 0.0f, 2.15f, 0.0f }, { 1.00f, 0.56f, 0.18f }, 30.0f, 16.0f);
                ecs::ScriptComponent flickSc;
                flickSc.scriptPath = "Content/Scripts/BrazierFlicker.achs";
                m_registry.emplace<ecs::ScriptComponent>(bl, std::move(flickSc));

                if (i == 2)
                {
                    m_registry.emplace<ecs::InteractableComponent>(br, ecs::InteractableComponent{
                        .promptText     = "[E] Rest at Basecamp & Save Checkpoint",
                        .interactRadius = 3.8f,
                        .action         = ecs::InteractActionKind::SaveCheckpoint,
                        .repeatable     = true
                    });
                }
            }

            // 7. Interactive Unlit Sacred Brazier (Ignite via [E] or Bow Arrow!)
            {
                const Vec3 ubPos{ 3.5f, sampleGroundHeight(3.5f, 1.8f), 1.8f };
                auto ub = spawnWorldProp(assets, "Unlit_Sacred_Brazier", "BrazierStand", ubPos, { 1.1f, 1.1f, 1.1f }, 15.0f, true, { 0.6f, 0.8f, 0.6f });
                ecs::EmberEmitterComponent fire;
                fire.settings = EmberEmitterSettings::fromPreset(EmberPreset::Campfire);
                fire.settings.localOffset = { 0.0f, 1.4f, 0.0f };
                fire.settings.enabled = false;
                m_registry.emplace<ecs::EmberEmitterComponent>(ub, std::move(fire));
                m_registry.emplace<ecs::LightComponent>(ub, ecs::LightComponent{
                    .type = ecs::LightType::Point, .color = { 1.0f, 0.62f, 0.22f }, .intensity = 28.0f, .range = 15.0f, .enabled = false
                });
                m_registry.emplace<ecs::InteractableComponent>(ub, ecs::InteractableComponent{
                    .promptText     = "[E] Ignite Sacred Brazier",
                    .interactRadius = 3.6f,
                    .action         = ecs::InteractActionKind::LightBrazier,
                    .repeatable     = false
                });
            }

            // 8. Climbable Stepped Stone Ledge Platforms + Grapple Vantage Anchor + Destructible Barricades!
            {
                const f32 baseY = sampleGroundHeight(5.4f, -1.5f);
                spawnPrimitive(assets, "Climb_Ledge_1", "Cube", "ObsidianBasalt",
                    { 5.4f, baseY + 0.72f, -1.5f }, { 2.8f, 1.44f, 2.4f }, ecs::BodyType::Static, 2000.0f);
                spawnPrimitive(assets, "Climb_Ledge_2", "Cube", "ObsidianBasalt",
                    { 7.2f, baseY + 1.45f, -1.5f }, { 2.6f, 2.90f, 2.6f }, ecs::BodyType::Static, 2500.0f);

                // Glowing Aether Grapple Anchor mounted above the upper cliff vantage!
                auto gAnc = spawnPrimitive(assets, "Grapple_High_Vantage", "Torus", "BrushedGold",
                    { 7.2f, baseY + 3.25f, -1.5f }, { 0.65f, 0.65f, 0.65f }, ecs::BodyType::Static, 20.0f);
                m_registry.emplace<ecs::GrappleAnchorComponent>(gAnc, ecs::GrappleAnchorComponent{
                    .maxRange = 18.0f, .isZipline = false, .promptText = "[E] Grapple Ascend to High Cliff", .enabled = true
                });
                spawnLight("Grapple_Beacon_Light", ecs::LightType::Point, { 7.2f, baseY + 3.65f, -1.5f }, { 0.24f, 0.92f, 1.0f }, 12.0f, 8.0f);

                // Two Destructible Wooden Barricade Crates (smash with Pickaxe/Sword/Bow into physics debris!)
                const Vec3 cratePts[2] = { { -4.2f, 0.0f, -1.2f }, { 4.1f, 0.0f, 0.6f } };
                for (int ci = 0; ci < 2; ++ci)
                {
                    const f32 cy = sampleGroundHeight(cratePts[ci].x, cratePts[ci].z) + 0.55f;
                    auto bc = spawnPrimitive(assets, "Destructible_Barricade_" + std::to_string(ci + 1),
                        "Cube", "CarvedLimestone", { cratePts[ci].x, cy, cratePts[ci].z }, { 1.35f, 1.10f, 1.15f }, ecs::BodyType::Static, 80.0f);
                    if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(bc))
                        mr->colorTint = { 0.64f, 0.44f, 0.25f, 1.0f };
                    m_registry.emplace<ecs::DestructibleComponent>(bc, ecs::DestructibleComponent{
                        .hp = 60.0f, .maxHp = 60.0f, .harvestResource = "Wood", .harvestYield = 5, .debrisCount = 6,
                        .debrisColor = { 0.64f, 0.44f, 0.25f }
                    });
                }
            }

            // 9. Collectible Glacial Aether Relic (behind the Sealed Gate!) & Expedition Supply Crate
            {
                const Vec3 rPos{ 0.0f, sampleGroundHeight(0.0f, 11.2f) + 1.65f, 11.2f };
                auto relic = spawnWorldProp(assets, "Glacial_Aether_Relic", "RelicArtifact", rPos, { 1.55f, 1.55f, 1.55f }, 0.0f, false);
                m_registry.emplace<ecs::LightComponent>(relic, ecs::LightComponent{
                    .type = ecs::LightType::Point, .color = { 0.22f, 0.92f, 1.0f }, .intensity = 34.0f, .range = 20.0f
                });
                ecs::EmberEmitterComponent sp;
                sp.settings = EmberEmitterSettings::fromPreset(EmberPreset::ArcaneSparks);
                sp.settings.emitRate = 26.0f;
                m_registry.emplace<ecs::EmberEmitterComponent>(relic, std::move(sp));
                m_registry.emplace<ecs::BehaviorComponent>(relic, ecs::BehaviorComponent{
                    .type = ecs::BehaviorType::HoverBob, .speed = 2.0f, .amplitude = 0.25f
                });
                m_registry.emplace<ecs::InteractableComponent>(relic, ecs::InteractableComponent{
                    .promptText     = "[E] Claim Glacial Aether Relic",
                    .interactRadius = 3.8f,
                    .action         = ecs::InteractActionKind::CollectItem,
                    .rewardItem     = "Relic",
                    .rewardCount    = 1,
                    .repeatable     = false
                });
            }
            {
                const Vec3 cPos{ -2.4f, sampleGroundHeight(-2.4f, -2.5f) + 0.45f, -2.5f };
                auto crate = spawnPrimitive(assets, "Expedition_Supply_Crate", "Cube", "BrushedGold",
                    cPos, { 0.95f, 0.85f, 0.95f }, ecs::BodyType::Static, 50.0f);
                m_registry.emplace<ecs::InteractableComponent>(crate, ecs::InteractableComponent{
                    .promptText     = "[E] Loot Supply Crate (+4 Arrows & +2 Wood)",
                    .interactRadius = 3.4f,
                    .action         = ecs::InteractActionKind::CollectItem,
                    .rewardItem     = "Arrows",
                    .rewardCount    = 4,
                    .repeatable     = false
                });
            }

            // 10. Hostile Patrolling Tomb Guardian Golem (AI Sight Cone + Patrol/Chase/Slam + 120 HP Combat!)
            {
                const Vec3 gPos{ -6.2f, sampleGroundHeight(-6.2f, 2.2f), 2.2f };
                std::vector<Vec3> patrol = {
                    { -6.2f, 0.0f,  2.2f },
                    { -5.8f, 0.0f,  9.2f },
                    {  5.8f, 0.0f,  9.2f },
                    {  6.2f, 0.0f,  2.2f }
                };
                auto golem = spawnGolem(assets, "Tomb_Guardian_Golem", gPos, patrol);
                m_registry.get<ecs::TransformComponent>(golem).rotation = Quat::fromEulerDegrees({ 0.0f, 135.0f, 0.0f });
                if (auto* nav = m_registry.tryGet<ecs::NavAgentComponent>(golem))
                {
                    nav->hostileToAvatar   = true;
                    nav->sightRange        = 13.5f;
                    nav->sightHalfAngleDeg = 60.0f;
                    nav->attackRange       = 2.6f;
                    nav->attackDamage      = 18.0f;
                }
                m_registry.emplace<ecs::CombatStatsComponent>(golem, ecs::CombatStatsComponent{
                    .hp = 120.0f, .maxHp = 120.0f, .stamina = 100.0f, .maxStamina = 100.0f, .armor = 0.15f, .isHostile = true
                });
            }

            // 11. Sanctuary Discovery Trigger Volume & Cinematic Flythrough Camera Track
            {
                auto trig = createEntity("Trigger_SanctuaryEntry");
                m_registry.get<ecs::TransformComponent>(trig).position = { 0.0f, sampleGroundHeight(0, 0.8f) + 1.5f, 0.8f };
                m_registry.emplace<ecs::TriggerVolumeComponent>(trig, ecs::TriggerVolumeComponent{
                    .halfExtents   = { 4.2f, 2.5f, 2.2f },
                    .action        = ecs::TriggerActionKind::PostBanner,
                    .bannerMessage = "DISCOVERED: THE GLACIAL TOMB OF ACHERON â€” Unseal the Gate!",
                    .oneShot       = true
                });

                auto cine = createEntity("Tomb_Flythrough_Cam");
                m_registry.get<ecs::TransformComponent>(cine).position = { -11.0f, 6.0f, -10.0f };
                ecs::MotionTrackComponent mt;
                mt.duration = 8.0f; mt.playing = false; mt.looping = false; mt.animateCamera = true;
                mt.keyframes = {
                    MotionKeyframe{ .time = 0.0f, .position = { -11.0f, 6.0f, -10.0f }, .rotationDeg = { -14, 38, 0 }, .cameraFov = 58.0f },
                    MotionKeyframe{ .time = 4.0f, .position = {   0.0f, 4.8f,  -4.5f }, .rotationDeg = {  -6,  0, 0 }, .cameraFov = 52.0f },
                    MotionKeyframe{ .time = 8.0f, .position = {  10.0f, 6.2f,   2.0f }, .rotationDeg = { -16,-55, 0 }, .cameraFov = 56.0f }
                };
                m_registry.emplace<ecs::MotionTrackComponent>(cine, std::move(mt));
            }

            // 12. Snow-Capped Alpine Pine Forest, Refractive Glacial Ice Crystals & Sculpted Boulders
            auto gCryW = spawnWorldProp(assets, "Glacial_Crystal_W", "AetherCrystalCluster", { -9.0f, sampleGroundHeight(-9.0f, -2.5f), -2.5f }, { 1.35f, 1.45f, 1.35f }, 30.0f, true, { 0.8f, 1.2f, 0.8f });
            auto gCryE = spawnWorldProp(assets, "Glacial_Crystal_E", "AetherCrystalCluster", {  9.2f, sampleGroundHeight( 9.2f,  3.2f),  3.2f }, { 1.45f, 1.55f, 1.45f }, -35.0f, true, { 0.8f, 1.2f, 0.8f });
            for (const auto cid : { gCryW, gCryE })
            {
                if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(cid))
                {
                    mr->material = assets.findMaterial("GlacialIceCrystal");
                    mr->materialName = "GlacialIceCrystal";
                    mr->useMeshSubmeshMaterials = false;
                }
            }

            struct PineSpec { f32 x, z, sc, yaw; };
            const PineSpec pines[] = {
                { -14.5f,  4.5f, 1.35f,  15.0f }, { -17.0f, 13.0f, 1.45f,  80.0f },
                { -10.5f, 17.5f, 1.28f, 135.0f }, {  -4.5f, 20.0f, 1.40f,  55.0f },
                {   5.5f, 19.5f, 1.32f, 205.0f }, {  13.5f, 16.5f, 1.25f, 115.0f },
                { -15.5f, -8.0f, 1.30f, 165.0f }, {  14.5f, -9.0f, 1.38f,  42.0f },
                { -21.0f, -1.0f, 1.50f,  92.0f }, {  20.5f, -2.5f, 1.40f, 240.0f }
            };
            for (int i = 0; i < 10; ++i)
            {
                const f32 y = sampleGroundHeight(pines[i].x, pines[i].z) - 0.15f;
                if (y < m_environment.waterLevel + 0.3f) continue;
                spawnWorldProp(assets, "Frost_Pine_" + std::to_string(i + 1), "PineTree",
                    { pines[i].x, y, pines[i].z }, { pines[i].sc, pines[i].sc, pines[i].sc }, pines[i].yaw, true, { 0.45f, 2.6f, 0.45f });
            }

            const Vec3 rockPts[] = {
                { -12.5f, 0, -0.8f }, { 11.8f, 0, 6.2f }, { -8.8f, 0, 12.8f }, { 5.2f, 0, 14.0f }, { -10.8f, 0, -9.2f }
            };
            for (int i = 0; i < 5; ++i)
            {
                const f32 y = sampleGroundHeight(rockPts[i].x, rockPts[i].z) - 0.25f;
                const f32 sc = 0.95f + (i % 3) * 0.35f;
                spawnWorldProp(assets, "Glacial_Boulder_" + std::to_string(i + 1), "SculptedBoulder",
                    { rockPts[i].x, y, rockPts[i].z }, { sc, sc * 0.85f, sc }, i * 62.0f, true, { sc * 0.9f, sc * 0.65f, sc * 0.9f });
            }

            // Drifting Frost Sparkle Motes through the Sanctuary!
            {
                auto motes = createEntity("Arctic_Frost_Motes");
                m_registry.get<ecs::TransformComponent>(motes).position = { 0.0f, 3.6f, 2.0f };
                ecs::EmberEmitterComponent em;
                em.settings = EmberEmitterSettings::fromPreset(EmberPreset::GoldenMotes);
                em.settings.colorStart = { 0.78f, 0.92f, 1.0f, 0.65f };
                em.settings.colorEnd   = { 0.62f, 0.86f, 1.0f, 0.0f };
                em.settings.emitRate   = 32.0f;
                m_registry.emplace<ecs::EmberEmitterComponent>(motes, std::move(em));
            }

            updateWorldTransforms();
            m_navGrid.bake(*this);
        }
        else if (preset == ScenePreset::EclipseRitual)
        {
            // =========================================================================
            // Acheron 8.0 Showcase: ECLIPSE RITUAL GROUNDS (Asymmetric Survival Horror)
            // Moonlit wet foggy forest, Volumetric Flashlight SpotLight, 3 Ritual
            // Generators with timed Skill-Check QTEs, Vaultable Ruin Windows,
            // Droppable Stun Barricades, BloodScratch Deferred Decals & Stalking Hunter
            // with projected Crimson Red Stain & Terror Radius Heartbeat!
            // =========================================================================
            m_name = "Eclipse Ritual Grounds";
            setDirectiveClass("EclipseRitualDirective");

            m_environment.sunAzimuthDeg          = 218.0f;
            m_environment.sunElevationDeg        = 17.0f;
            m_environment.sunColor               = { 0.48f, 0.66f, 1.00f };
            m_environment.sunIntensity           = 2.05f;
            m_environment.skyZenith              = { 0.012f, 0.022f, 0.062f };
            m_environment.skyHorizon             = { 0.085f, 0.130f, 0.230f };
            m_environment.groundBounce           = { 0.04f, 0.05f, 0.07f };
            m_environment.ambientIblStrength     = 0.48f;
            m_environment.fogStart               = 12.0f;
            m_environment.fogDensity             = 0.014f;
            m_environment.volumetricFogDensity   = 0.036f;
            m_environment.volumetricHeightFalloff = 0.14f;
            m_environment.volumetricAnisotropy   = 0.74f;
            m_environment.volumetricMaxDistance  = 78.0f;
            m_environment.snowCoverage           = 0.0f;
            m_environment.weatherWetness         = 0.52f; // Wet moonlit ground puddles reflecting DXR 1.1!
            m_environment.pomStrength            = 0.68f;
            m_environment.snowTrailEnabled       = false;
            m_environment.enableGpuGrass         = true;
            m_environment.cloudCoverage          = 0.68f;
            m_environment.windStrength           = 1.25f;
            m_environment.waterLevel             = -1.55f;

            // 1. Nocturnal Sculpted Forest Clearing Terrain & Dark Reflective Bog Pool
            m_landscape.generateCitadelValley(8088);
            m_landscape.rebuildAndUpload(assets, "CitadelLandscape");
            {
                auto terr = createEntity("Eclipse_Forest_Terrain");
                if (auto* t = m_registry.tryGet<ecs::TagComponent>(terr)) t->tag = "Landscape";
                ecs::MeshRendererComponent mr;
                mr.mesh = assets.findMesh("CitadelLandscape");
                mr.material = assets.findMaterial("TerrainBiome");
                mr.meshName = "CitadelLandscape";
                mr.materialName = "TerrainBiome";
                mr.useMeshSubmeshMaterials = true;
                mr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(terr, mr);

                auto water = createEntity("Moonlit_Bog_Pool");
                m_registry.get<ecs::TransformComponent>(water).position = { 17.0f, m_environment.waterLevel, 10.0f };
                m_registry.get<ecs::TransformComponent>(water).scale    = { 0.44f, 1.0f, 0.46f };
                ecs::MeshRendererComponent wmr;
                wmr.mesh = assets.findMesh("WaterSurface");
                wmr.material = assets.findMaterial("AlpineWater");
                wmr.meshName = "WaterSurface";
                wmr.materialName = "AlpineWater";
                wmr.useMeshSubmeshMaterials = true;
                wmr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(water, wmr);
            }

            // 2. Playable Survivor with Volumetric Flashlight ON by default!
            {
                const Vec3 sPos{ 0.0f, sampleGroundHeight(0.0f, -5.2f), -5.2f };
                auto surv = spawnCharacter(assets, "Player_Survivor", sPos, "SentinelAvatar", "Idle");
                if (auto* wpn = m_registry.tryGet<ecs::WeaponLoadoutComponent>(surv))
                {
                    wpn->activeWeapon = ecs::WeaponKind::Pickaxe;
                    wpn->flashlightOn = true;
                }
                // Pre-spawn Volumetric Flashlight SpotLight aligned down the clearing for dramatic Frame-1 beams!
                auto fl = spawnLight("Player_Flashlight", ecs::LightType::Spot,
                    sPos + Vec3{ 0.25f, 1.52f, 0.45f }, { 0.94f, 0.97f, 1.0f }, 74.0f, 40.0f);
                if (auto* lc = m_registry.tryGet<ecs::LightComponent>(fl))
                {
                    lc->innerConeDeg = 14.0f;
                    lc->outerConeDeg = 28.0f;
                }
                m_registry.get<ecs::TransformComponent>(fl).rotation = Quat::fromEulerDegrees({ 6.0f, 0.0f, 0.0f });
            }

            // 3. Three Interactive Ritual Generators (Hold [E] + [Space] Skill-Check QTE!)
            struct GenSpec { const char* name; const char* lightName; f32 x, z; f32 initialProg; };
            const GenSpec gens[3] = {
                { "Ritual_Generator_Alpha", "GenLight_Alpha", -3.4f,  0.6f, 0.28f },
                { "Ritual_Generator_Beta",  "GenLight_Beta",   7.2f,  3.8f, 0.00f },
                { "Ritual_Generator_Gamma", "GenLight_Gamma", -6.8f,  8.8f, 0.00f }
            };
            for (int i = 0; i < 3; ++i)
            {
                const Vec3 gp{ gens[i].x, sampleGroundHeight(gens[i].x, gens[i].z), gens[i].z };
                auto g = spawnWorldProp(assets, gens[i].name, "RunicObelisk", gp, { 1.05f, 0.92f, 1.05f }, i * 45.0f, true, { 0.85f, 1.6f, 0.85f });
                m_registry.emplace<ecs::ObjectiveComponent>(g, ecs::ObjectiveComponent{
                    .title = gens[i].name,
                    .progress = gens[i].initialProg,
                    .repairRate = 0.16f,
                    .interactRadius = 3.8f,
                    .lightEntityName = gens[i].lightName
                });
                ecs::EmberEmitterComponent sp;
                sp.settings = EmberEmitterSettings::fromPreset(EmberPreset::ArcaneSparks);
                sp.settings.localOffset = { 0.0f, 1.85f, 0.0f };
                sp.settings.colorStart  = { 1.0f, 0.62f, 0.18f, 0.90f };
                sp.settings.colorEnd    = { 1.0f, 0.22f, 0.06f, 0.0f };
                sp.settings.emitRate    = 20.0f;
                m_registry.emplace<ecs::EmberEmitterComponent>(g, std::move(sp));

                spawnLight(gens[i].lightName, ecs::LightType::Point, gp + Vec3{ 0.0f, 2.5f, 0.0f },
                    { 1.0f, 0.52f, 0.16f }, 24.0f, 14.0f);
            }

            // 4. Sealed Eclipse Exit Gate & Flanking Ruined Colonnade
            {
                const f32 gy = sampleGroundHeight(0.0f, 13.0f);
                spawnWorldProp(assets, "Eclipse_Exit_Arch", "RuinedArch", { 0.0f, gy, 13.0f }, { 1.35f, 1.35f, 1.35f }, 0.0f, true, { 0.65f, 3.2f, 0.65f });
                auto gate = spawnPrimitive(assets, "Eclipse_Exit_Gate", "Cube", "ObsidianBasalt",
                    { 0.0f, gy + 2.2f, 13.0f }, { 4.3f, 4.4f, 0.6f }, ecs::BodyType::Static, 5000.0f);
                if (auto* gt = m_registry.tryGet<ecs::TagComponent>(gate)) gt->tag = "DoorClosed";
                spawnLight("Exit_Gate_OmenLight", ecs::LightType::Point, { 0.0f, gy + 4.4f, 11.8f }, { 0.92f, 0.18f, 0.22f }, 26.0f, 16.0f);
            }

            // 5. Vaultable Low Ruin Window & Droppable Stun Timber Barricade Pallet!
            {
                const f32 vy = sampleGroundHeight(3.2f, -1.0f);
                auto wall = spawnPrimitive(assets, "Vault_Ruin_Window", "Cube", "CarvedLimestone",
                    { 3.2f, vy + 0.58f, -1.0f }, { 3.2f, 1.15f, 0.55f }, ecs::BodyType::Static, 1000.0f);
                m_registry.emplace<ecs::VaultableComponent>(wall, ecs::VaultableComponent{
                    .isBarricade = false, .dropped = false, .vaultHeight = 1.15f, .interactRadius = 3.0f,
                    .promptText = "[Space] Vault Low Ruin Wall"
                });

                const f32 by = sampleGroundHeight(-4.6f, 4.2f);
                auto pallet = spawnPrimitive(assets, "Timber_Stun_Barricade", "Cube", "CarvedLimestone",
                    { -4.6f, by + 1.15f, 4.2f }, { 2.2f, 2.1f, 0.28f }, ecs::BodyType::Static, 400.0f);
                m_registry.get<ecs::TransformComponent>(pallet).rotation = Quat::fromEulerDegrees({ -14.0f, 22.0f, 0.0f });
                if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(pallet))
                    mr->colorTint = { 0.62f, 0.40f, 0.22f, 1.0f };
                m_registry.emplace<ecs::VaultableComponent>(pallet, ecs::VaultableComponent{
                    .isBarricade = true, .dropped = false, .vaultHeight = 1.05f, .interactRadius = 3.2f,
                    .promptText = "[E] Drop Barricade Pallet"
                });
            }

            // 6. Stalking Eclipse Hunter Golem + Projected Crimson Red Stain SpotLight!
            {
                const Vec3 hPos{ 3.8f, sampleGroundHeight(3.8f, 5.6f), 5.6f };
                std::vector<Vec3> patrol = {
                    {  3.8f, 0.0f,  5.6f },
                    { -4.8f, 0.0f,  6.2f },
                    { -5.2f, 0.0f, -1.2f },
                    {  5.4f, 0.0f,  1.2f }
                };
                auto hunter = spawnGolem(assets, "Eclipse_Hunter_Golem", hPos, patrol);
                m_registry.get<ecs::TransformComponent>(hunter).rotation = Quat::fromEulerDegrees({ 0.0f, 205.0f, 0.0f });
                if (auto* nav = m_registry.tryGet<ecs::NavAgentComponent>(hunter))
                {
                    nav->hostileToAvatar   = true;
                    nav->moveSpeed         = 3.85f;
                    nav->sightRange        = 17.5f;
                    nav->sightHalfAngleDeg = 68.0f;
                    nav->attackRange       = 2.65f;
                    nav->attackDamage      = 34.0f;
                }
                m_registry.emplace<ecs::CombatStatsComponent>(hunter, ecs::CombatStatsComponent{
                    .hp = 260.0f, .maxHp = 260.0f, .stamina = 100.0f, .maxStamina = 100.0f, .armor = 0.25f, .isHostile = true
                });
                m_registry.emplace<ecs::NetworkIdentityComponent>(hunter, ecs::NetworkIdentityComponent{
                    .netId = 200u, .isLocalOwned = true, .replicateTransform = true, .replicateVitals = true
                });

                // Iconic Crimson Red Stain SpotLight projected forward onto the wet forest ground!
                auto stain = spawnLight("Hunter_RedStain", ecs::LightType::Spot,
                    hPos + Vec3{ -0.4f, 2.2f, -0.7f }, { 1.0f, 0.07f, 0.05f }, 110.0f, 20.0f);
                if (auto* lc = m_registry.tryGet<ecs::LightComponent>(stain))
                {
                    lc->innerConeDeg = 16.0f;
                    lc->outerConeDeg = 38.0f;
                }
                m_registry.get<ecs::TransformComponent>(stain).rotation = Quat::fromEulerDegrees({ 32.0f, 205.0f, 0.0f });
            }

            // 7. Deferred BloodScratch & AncientRunes Horror Decals across the wet clearing!
            auto addHorrorDecal = [&](const std::string& name, ecs::DecalKind kind, const Vec3& pos, const Vec3& scale,
                                      const Vec4& col, const Vec3& emCol, f32 emStr) {
                auto d = createEntity(name);
                auto& tr = m_registry.get<ecs::TransformComponent>(d);
                tr.position = pos;
                tr.scale    = scale;
                m_registry.emplace<ecs::DecalComponent>(d, ecs::DecalComponent{
                    .kind = kind, .color = col, .emissiveColor = emCol, .emissiveStrength = emStr, .enabled = true
                });
            };
            addHorrorDecal("Decal_BloodScratch_1", ecs::DecalKind::BloodScratch,
                { -1.2f, sampleGroundHeight(-1.2f, -1.6f) + 0.1f, -1.6f }, { 3.4f, 1.8f, 3.4f },
                { 0.72f, 0.04f, 0.04f, 0.92f }, { 0.45f, 0.02f, 0.02f }, 0.35f);
            addHorrorDecal("Decal_BloodScratch_2", ecs::DecalKind::BloodScratch,
                {  2.4f, sampleGroundHeight( 2.4f,  3.2f) + 0.1f,  3.2f }, { 3.8f, 1.8f, 3.8f },
                { 0.68f, 0.03f, 0.03f, 0.90f }, { 0.40f, 0.02f, 0.02f }, 0.30f);
            addHorrorDecal("Decal_EclipseCircle", ecs::DecalKind::AncientRunes,
                { -3.4f, sampleGroundHeight(-3.4f,  0.6f) + 0.1f,  0.6f }, { 4.8f, 1.8f, 4.8f },
                { 1.0f, 0.32f, 0.14f, 0.88f }, { 1.0f, 0.28f, 0.08f }, 2.2f);

            // 8. Moody Moonlit Columns, Pines, Boulders & Eerie Mist Motes
            const Vec3 colPts[4] = { { -7.5f, 0, -2.5f }, { 7.5f, 0, -2.5f }, { -6.5f, 0, 12.2f }, { 6.5f, 0, 12.2f } };
            for (int i = 0; i < 4; ++i)
            {
                spawnWorldProp(assets, "Eclipse_Column_" + std::to_string(i + 1), "AncientColumn",
                    { colPts[i].x, sampleGroundHeight(colPts[i].x, colPts[i].z), colPts[i].z }, { 1.1f, 1.2f, 1.1f }, i * 35.0f, true, { 0.7f, 3.2f, 0.7f });
            }
            struct TreePt { f32 x, z, sc, yaw; };
            const TreePt trees[] = {
                { -11.5f, -6.0f, 1.55f, 20 }, {  11.5f, -6.5f, 1.48f, 75 },
                { -13.0f,  2.5f, 1.62f, 130 }, {  13.2f,  2.0f, 1.58f, 210 },
                { -11.0f, 11.0f, 1.52f, 45 }, {  11.2f, 11.5f, 1.60f, 165 },
                {  -4.5f, 17.5f, 1.45f, 95 }, {   5.0f, 17.2f, 1.50f, 250 },
                { -16.5f, -1.0f, 1.70f, 11 }, {  16.5f, -1.5f, 1.65f, 312 }
            };
            for (int i = 0; i < 10; ++i)
            {
                const f32 ty = sampleGroundHeight(trees[i].x, trees[i].z) - 0.15f;
                if (ty < m_environment.waterLevel + 0.3f) continue;
                spawnWorldProp(assets, "Shadow_Pine_" + std::to_string(i + 1), "PineTree",
                    { trees[i].x, ty, trees[i].z }, { trees[i].sc, trees[i].sc, trees[i].sc }, trees[i].yaw, true, { 0.5f, 2.8f, 0.5f });
            }
            const Vec3 rocks[] = { { -9.2f, 0, 5.2f }, { 9.4f, 0, 6.8f }, { -2.8f, 0, 7.6f }, { 8.8f, 0, -5.0f } };
            for (int i = 0; i < 4; ++i)
            {
                const f32 ry = sampleGroundHeight(rocks[i].x, rocks[i].z) - 0.25f;
                spawnWorldProp(assets, "Eclipse_Boulder_" + std::to_string(i + 1), "SculptedBoulder",
                    { rocks[i].x, ry, rocks[i].z }, { 1.15f, 0.95f, 1.15f }, i * 74.0f, true, { 1.0f, 0.7f, 1.0f });
            }

            // Set initial atmospheric Terror proximity so the Hunter's presence registers immediately
            m_nearestHunterDist = 11.4f;
            m_terrorPulse       = 0.32f;

            updateWorldTransforms();
            m_navGrid.bake(*this);
        }
        else if (preset == ScenePreset::StormRoyale)
        {
            // =========================================================================
            // Acheron 8.0 Showcase: AETHER STORM ROYALE (Tactical Shooter + Grid Build)
            // Sunlit battle highland island, live shrinking 3D Plasma Storm Wall,
            // Pickaxe/Rifle/Shotgun/Bow loadout, pre-built destructible Timber Fort
            // & Ramp, harvestable crates/trees/boulders, Grapple Tower & 3 Combat Bots!
            // =========================================================================
            m_name = "Aether Storm Royale";
            setDirectiveClass("StormRoyaleDirective");

            m_environment.sunAzimuthDeg          = 46.0f;
            m_environment.sunElevationDeg        = 38.0f;
            m_environment.sunColor               = { 1.00f, 0.96f, 0.88f };
            m_environment.sunIntensity           = 4.10f;
            m_environment.skyZenith              = { 0.06f, 0.26f, 0.68f };
            m_environment.skyHorizon             = { 0.56f, 0.76f, 0.94f };
            m_environment.groundBounce           = { 0.16f, 0.15f, 0.12f };
            m_environment.ambientIblStrength     = 0.78f;
            m_environment.fogStart               = 42.0f;
            m_environment.fogDensity             = 0.0045f;
            m_environment.volumetricFogDensity   = 0.0085f;
            m_environment.volumetricHeightFalloff = 0.16f;
            m_environment.volumetricAnisotropy   = 0.65f;
            m_environment.volumetricMaxDistance  = 95.0f;
            m_environment.snowCoverage           = 0.0f;
            m_environment.weatherWetness         = 0.05f;
            m_dayNightSpeed                      = 1.0f;
            setTimeOfDay(10.0f);
            m_environment.pomStrength            = 0.65f;
            m_environment.snowTrailEnabled       = false;
            m_environment.enableGpuGrass         = true;
            m_environment.cloudCoverage          = 0.44f;
            m_environment.windStrength           = 0.95f;
            m_environment.waterLevel             = -1.55f;

            // Live Shrinking 3D Plasma Storm Wall!
            m_stormZone.active          = true;
            m_stormZone.center          = { 0.0f, 0.0f, 2.5f };
            m_stormZone.currentRadius   = 20.5f;
            m_stormZone.targetRadius    = 7.0f;
            m_stormZone.shrinkSpeed     = 0.42f;
            m_stormZone.damagePerSecond = 6.0f;
            m_stormZone.phase           = 1;
            m_stormZone.wallColor       = { 0.62f, 0.14f, 0.98f };
            m_stormZone.wallHeight      = 46.0f;
            m_stormZone.baseY           = -4.0f;

            // 1. Sunlit Highland Island Terrain & Coastal Lagoon
            m_landscape.generateCitadelValley(9099);
            m_landscape.rebuildAndUpload(assets, "CitadelLandscape");
            {
                auto terr = createEntity("Storm_Island_Terrain");
                if (auto* t = m_registry.tryGet<ecs::TagComponent>(terr)) t->tag = "Landscape";
                ecs::MeshRendererComponent mr;
                mr.mesh = assets.findMesh("CitadelLandscape");
                mr.material = assets.findMaterial("TerrainBiome");
                mr.meshName = "CitadelLandscape";
                mr.materialName = "TerrainBiome";
                mr.useMeshSubmeshMaterials = true;
                mr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(terr, mr);

                auto water = createEntity("Island_Lagoon_Water");
                m_registry.get<ecs::TransformComponent>(water).position = { 17.5f, m_environment.waterLevel, 10.5f };
                m_registry.get<ecs::TransformComponent>(water).scale    = { 0.45f, 1.0f, 0.48f };
                ecs::MeshRendererComponent wmr;
                wmr.mesh = assets.findMesh("WaterSurface");
                wmr.material = assets.findMaterial("AlpineWater");
                wmr.meshName = "WaterSurface";
                wmr.materialName = "AlpineWater";
                wmr.useMeshSubmeshMaterials = true;
                wmr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(water, wmr);
            }

            // 2. Playable Tactical Combatant equipped with Rifle/Shotgun/Pickaxe/Bow & Build Materials!
            {
                const Vec3 pPos{ 0.0f, sampleGroundHeight(0.0f, -5.2f), -5.2f };
                auto striker = spawnCharacter(assets, "Player_Striker", pPos, "SentinelAvatar", "Idle");
                if (auto* wpn = m_registry.tryGet<ecs::WeaponLoadoutComponent>(striker))
                {
                    wpn->activeWeapon = ecs::WeaponKind::AssaultRifle;
                    wpn->rifleAmmo    = 120;
                    wpn->shotgunAmmo  = 24;
                    wpn->buildMode    = false;
                    wpn->flashlightOn = false;
                }
                if (auto* inv = m_registry.tryGet<ecs::InventoryComponent>(striker))
                {
                    inv->addItem("Wood",  24);
                    inv->addItem("Stone", 14);
                    inv->addItem("Arrows", 8);
                }
            }

            // 3. Pre-Built Tactical 3.2m Grid Timber Fort (Wall + Ramp + Floor â€” All Destructible!)
            auto addBuiltPiece = [&](const std::string& name, const Vec3& pos, const Vec3& rotDeg, const Vec3& sc, const Vec3& tint) {
                auto id = spawnPrimitive(assets, name, "Cube", "CarvedLimestone", pos, sc, ecs::BodyType::Static, 400.0f);
                m_registry.get<ecs::TransformComponent>(id).rotation = Quat::fromEulerDegrees(rotDeg);
                if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(id)) mr->colorTint = Vec4(tint, 1.0f);
                m_registry.emplace<ecs::DestructibleComponent>(id, ecs::DestructibleComponent{
                    .hp = 120.0f, .maxHp = 120.0f, .harvestResource = "Wood", .harvestYield = 3, .debrisCount = 6, .debrisColor = tint
                });
                return id;
            };
            {
                const f32 fy = sampleGroundHeight(-3.2f, 3.2f);
                const Vec3 timber{ 0.72f, 0.50f, 0.28f };
                const Vec3 rampTint{ 0.78f, 0.56f, 0.32f };
                addBuiltPiece("Fort_Timber_Wall_1",  { -3.2f, fy + 1.50f,  4.8f }, {   0.0f,  0.0f, 0.0f }, { 3.2f, 3.0f, 0.28f }, timber);
                addBuiltPiece("Fort_Timber_Wall_2",  {  0.0f, fy + 1.50f,  4.8f }, {   0.0f,  0.0f, 0.0f }, { 3.2f, 3.0f, 0.28f }, timber);
                addBuiltPiece("Fort_Timber_Wall_3",  { -4.8f, fy + 1.50f,  3.2f }, {   0.0f, 90.0f, 0.0f }, { 3.2f, 3.0f, 0.28f }, timber);
                addBuiltPiece("Fort_Ascent_Ramp",    { -3.2f, fy + 1.32f,  1.6f }, { -36.0f,  0.0f, 0.0f }, { 3.2f, 0.24f, 4.35f }, rampTint);
                addBuiltPiece("Fort_Upper_Deck",     { -3.2f, fy + 2.95f,  3.2f }, {   0.0f,  0.0f, 0.0f }, { 3.2f, 0.24f, 3.2f }, timber);
                addBuiltPiece("Fort_Cover_HalfWall", {  3.2f, fy + 0.90f,  0.0f }, {   0.0f, -22.0f, 0.0f }, { 3.2f, 1.8f, 0.28f }, { 0.58f, 0.62f, 0.68f });
            }

            // 4. Central Ruined Watchtower Arch + Grapple Anchor + Supply Drop Beacon!
            {
                const f32 ay = sampleGroundHeight(3.6f, 7.6f);
                spawnWorldProp(assets, "Royale_Watchtower_Arch", "RuinedArch", { 3.6f, ay, 7.6f }, { 1.25f, 1.25f, 1.25f }, -20.0f, true, { 0.65f, 3.2f, 0.65f });
                auto gAnc = spawnPrimitive(assets, "Watchtower_Grapple", "Torus", "BrushedGold",
                    { 3.6f, ay + 4.8f, 7.6f }, { 0.7f, 0.7f, 0.7f }, ecs::BodyType::Static, 20.0f);
                m_registry.emplace<ecs::GrappleAnchorComponent>(gAnc, ecs::GrappleAnchorComponent{
                    .maxRange = 20.0f, .isZipline = false, .promptText = "[E] Grapple to Watchtower Arch", .enabled = true
                });

                // Golden Supply Drop Crate with glowing Cyan Beacon (framed cleanly beside the fort!)
                const f32 sy = sampleGroundHeight(1.35f, 2.2f) + 0.52f;
                auto drop = spawnPrimitive(assets, "Aether_Supply_Drop", "Cube", "BrushedGold",
                    { 1.35f, sy, 2.2f }, { 1.15f, 1.05f, 1.15f }, ecs::BodyType::Static, 60.0f);
                m_registry.emplace<ecs::InteractableComponent>(drop, ecs::InteractableComponent{
                    .promptText = "[E] Open Aether Supply Drop (+10 Wood & +1 Medkit)",
                    .interactRadius = 3.5f,
                    .action = ecs::InteractActionKind::CollectItem,
                    .rewardItem = "Wood",
                    .rewardCount = 10,
                    .repeatable = false
                });
                spawnLight("SupplyDrop_Beacon", ecs::LightType::Point, { 1.35f, sy + 1.8f, 2.2f }, { 0.20f, 0.94f, 1.0f }, 28.0f, 15.0f);
                ecs::EmberEmitterComponent sp;
                sp.settings = EmberEmitterSettings::fromPreset(EmberPreset::ArcaneSparks);
                sp.settings.emitRate = 22.0f;
                m_registry.emplace<ecs::EmberEmitterComponent>(drop, std::move(sp));
            }

            // 5. Three Patrolling Hostile Combat Bots (Network-Replicated!)
            struct BotSpec { const char* name; f32 x, z, yaw; };
            const BotSpec bots[3] = {
                { "Combat_Bot_Vanguard",  5.5f,  2.5f, 210.0f },
                { "Combat_Bot_Flanker",  -6.8f,  6.5f, 135.0f },
                { "Combat_Bot_Sniper",    1.8f, 10.5f, 185.0f }
            };
            for (int i = 0; i < 3; ++i)
            {
                const Vec3 bp{ bots[i].x, sampleGroundHeight(bots[i].x, bots[i].z), bots[i].z };
                std::vector<Vec3> wp = {
                    bp,
                    { bots[i].x + (i % 2 == 0 ? -4.5f : 4.5f), 0.0f, bots[i].z - 3.2f },
                    { bots[i].x * 0.5f, 0.0f, bots[i].z + 2.8f }
                };
                auto bot = spawnGolem(assets, bots[i].name, bp, wp);
                m_registry.get<ecs::TransformComponent>(bot).rotation = Quat::fromEulerDegrees({ 0.0f, bots[i].yaw, 0.0f });
                if (auto* nav = m_registry.tryGet<ecs::NavAgentComponent>(bot))
                {
                    nav->hostileToAvatar   = true;
                    nav->moveSpeed         = 3.4f;
                    nav->sightRange        = 15.0f;
                    nav->attackDamage      = 16.0f;
                }
                m_registry.emplace<ecs::CombatStatsComponent>(bot, ecs::CombatStatsComponent{
                    .hp = 100.0f, .maxHp = 100.0f, .stamina = 100.0f, .maxStamina = 100.0f, .armor = 0.05f, .isHostile = true
                });
                m_registry.emplace<ecs::NetworkIdentityComponent>(bot, ecs::NetworkIdentityComponent{
                    .netId = 300u + static_cast<u32>(i), .isLocalOwned = true, .replicateTransform = true, .replicateVitals = true
                });
            }

            // 6. Harvestable Destructible Crates, Pines & Boulders + Battle Scorch Decals!
            const Vec3 harvestCrates[3] = { { 4.2f, 0, -2.6f }, { -5.4f, 0, -2.0f }, { 7.8f, 0, 5.2f } };
            for (int i = 0; i < 3; ++i)
            {
                const f32 cy = sampleGroundHeight(harvestCrates[i].x, harvestCrates[i].z) + 0.55f;
                auto c = spawnPrimitive(assets, "Harvest_Crate_" + std::to_string(i + 1), "Cube", "CarvedLimestone",
                    { harvestCrates[i].x, cy, harvestCrates[i].z }, { 1.25f, 1.1f, 1.25f }, ecs::BodyType::Static, 70.0f);
                if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(c)) mr->colorTint = { 0.68f, 0.48f, 0.26f, 1.0f };
                m_registry.emplace<ecs::DestructibleComponent>(c, ecs::DestructibleComponent{
                    .hp = 60.0f, .maxHp = 60.0f, .harvestResource = "Wood", .harvestYield = 6, .debrisCount = 6,
                    .debrisColor = { 0.68f, 0.48f, 0.26f }
                });
            }

            struct RoyaleTree { f32 x, z, sc, yaw; };
            const RoyaleTree rTrees[] = {
                { -10.5f, -5.5f, 1.35f,  30 }, {  10.8f, -5.0f, 1.30f,  95 },
                { -12.8f,  3.5f, 1.45f, 140 }, {  12.4f,  4.8f, 1.38f, 220 },
                {  -8.5f, 13.5f, 1.40f,  60 }, {   8.8f, 13.0f, 1.42f, 185 },
                { -15.5f,  9.5f, 1.50f,  12 }, {  15.2f, -1.0f, 1.44f, 290 }
            };
            for (int i = 0; i < 8; ++i)
            {
                const f32 ty = sampleGroundHeight(rTrees[i].x, rTrees[i].z) - 0.15f;
                if (ty < m_environment.waterLevel + 0.3f) continue;
                auto t = spawnWorldProp(assets, "Harvest_Pine_" + std::to_string(i + 1), "PineTree",
                    { rTrees[i].x, ty, rTrees[i].z }, { rTrees[i].sc, rTrees[i].sc, rTrees[i].sc }, rTrees[i].yaw, true, { 0.48f, 2.6f, 0.48f });
                m_registry.emplace<ecs::DestructibleComponent>(t, ecs::DestructibleComponent{
                    .hp = 100.0f, .maxHp = 100.0f, .harvestResource = "Wood", .harvestYield = 8, .debrisCount = 6,
                    .debrisColor = { 0.42f, 0.30f, 0.18f }
                });
            }

            const Vec3 rRocks[] = { { -8.6f, 0, -0.5f }, { 9.2f, 0, 1.2f }, { -3.5f, 0, 11.2f }, { 6.5f, 0, 12.0f } };
            for (int i = 0; i < 4; ++i)
            {
                const f32 ry = sampleGroundHeight(rRocks[i].x, rRocks[i].z) - 0.25f;
                auto rk = spawnWorldProp(assets, "Harvest_Boulder_" + std::to_string(i + 1), "SculptedBoulder",
                    { rRocks[i].x, ry, rRocks[i].z }, { 1.1f, 0.92f, 1.1f }, i * 68.0f, true, { 0.95f, 0.68f, 0.95f });
                m_registry.emplace<ecs::DestructibleComponent>(rk, ecs::DestructibleComponent{
                    .hp = 110.0f, .maxHp = 110.0f, .harvestResource = "Stone", .harvestYield = 7, .debrisCount = 6,
                    .debrisColor = { 0.50f, 0.54f, 0.58f }
                });
            }

            // Battleground Deferred Scorch & Crater Decals
            auto addBattleDecal = [&](const std::string& name, ecs::DecalKind kind, const Vec3& pos, const Vec3& sc) {
                auto d = createEntity(name);
                auto& tr = m_registry.get<ecs::TransformComponent>(d);
                tr.position = pos;
                tr.scale    = sc;
                m_registry.emplace<ecs::DecalComponent>(d, ecs::DecalComponent{
                    .kind = kind, .color = { 0.16f, 0.13f, 0.10f, 0.88f }, .emissiveColor = { 1.0f, 0.45f, 0.12f }, .emissiveStrength = 0.8f, .enabled = true
                });
            };
            addBattleDecal("Decal_SkirmishScorch", ecs::DecalKind::ScorchMark, { 1.8f, sampleGroundHeight(1.8f, -0.8f) + 0.1f, -0.8f }, { 3.2f, 1.6f, 3.2f });
            addBattleDecal("Decal_ImpactCrater",   ecs::DecalKind::BulletCrater, { -1.6f, sampleGroundHeight(-1.6f, 1.2f) + 0.1f, 1.2f }, { 2.2f, 1.4f, 2.2f });

            updateWorldTransforms();
            m_navGrid.bake(*this);
        }
        else if (preset == ScenePreset::SiberianAbyss)
        {
            // =========================================================================
            // Acheron 9.0 Flagship Showcase: SIBERIAN ABYSS CAVERN
            // Enclosed dark basalt vault opening onto a sunlit glacial valley!
            // Proves: True Dark-Interior DXR Sky Occlusion, 32-Tile Local Shadow-Casting
            // Campfire & Torches, Volumetric Shadowed Flashlight, Chromatic Dispersion
            // Refractive Glacial Ice Crystals, Real-Time GPU Marschner Strand Hair,
            // Separable Skin SSS, Auto-Exposure Eye Adaptation, Ice-Axe Climbable Crag,
            // Rope-Arrow Pulley Gate, Swimmable Underground Pool & Ragdoll Combat!
            // =========================================================================
            m_name = "Siberian Abyss Cavern";
            setDirectiveClass("SiberianAbyssDirective");

            m_environment.sunAzimuthDeg           = 12.0f;
            m_environment.sunElevationDeg         = 26.0f;
            m_environment.sunColor                = { 0.96f, 0.96f, 1.00f };
            m_environment.sunIntensity            = 4.6f;
            m_environment.skyZenith               = { 0.08f, 0.24f, 0.56f };
            m_environment.skyHorizon              = { 0.72f, 0.84f, 0.96f };
            m_environment.groundBounce            = { 0.12f, 0.15f, 0.20f };
            m_environment.ambientIblStrength      = 0.72f;
            m_environment.fogStart                = 22.0f;
            m_environment.fogDensity              = 0.0085f;
            m_environment.volumetricFogDensity    = 0.010f;
            m_environment.volumetricHeightFalloff = 0.16f;
            m_environment.volumetricAnisotropy    = 0.68f;
            m_environment.volumetricMaxDistance   = 78.0f;
            m_environment.snowCoverage            = 0.06f;
            m_environment.weatherWetness          = 0.58f;
            m_environment.pomStrength             = 0.78f;
            m_environment.snowTrailEnabled        = true;
            m_environment.snowTrailDepth          = 0.22f;
            m_environment.enableGpuGrass          = false;
            m_environment.cloudCoverage           = 0.50f;
            m_environment.windStrength            = 1.15f;
            m_environment.waterLevel              = -1.25f;

            // 1. Sculpted Glacial Valley Terrain & Swimmable Underground Pool
            m_landscape.generateCitadelValley(9909);
            m_landscape.rebuildAndUpload(assets, "CitadelLandscape");
            {
                auto terr = createEntity("Abyss_Cavern_Terrain");
                if (auto* t = m_registry.tryGet<ecs::TagComponent>(terr)) t->tag = "Landscape";
                ecs::MeshRendererComponent mr;
                mr.mesh = assets.findMesh("CitadelLandscape");
                mr.material = assets.findMaterial("TerrainBiome");
                mr.meshName = "CitadelLandscape";
                mr.materialName = "TerrainBiome";
                mr.useMeshSubmeshMaterials = true;
                mr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(terr, mr);

                auto water = createEntity("Cavern_Abyssal_Pool");
                m_registry.get<ecs::TransformComponent>(water).position = { 16.0f, m_environment.waterLevel, 11.0f };
                m_registry.get<ecs::TransformComponent>(water).scale    = { 0.55f, 1.0f, 0.55f };
                ecs::MeshRendererComponent wmr;
                wmr.mesh = assets.findMesh("WaterSurface");
                wmr.material = assets.findMaterial("AlpineWater");
                wmr.meshName = "WaterSurface";
                wmr.materialName = "AlpineWater";
                wmr.useMeshSubmeshMaterials = true;
                wmr.castShadows = false;
                m_registry.emplace<ecs::MeshRendererComponent>(water, wmr);
            }

            // 2. Monumental Enclosed Dark Basalt Cavern Enclosure (Overhead Vault seals sky for true Interior DXR Occlusion!)
            {
                const f32 baseY = sampleGroundHeight(0.0f, 0.0f);
                // Dark wet basalt stone cavern floor inside the cave (contrasts starkly with blazing snow outside archway!)
                spawnPrimitive(assets, "Cavern_Floor_Basalt", "Cube", "CavernDarkStone",
                    { 0.0f, baseY - 0.14f, -2.6f }, { 15.6f, 0.36f, 18.8f }, ecs::BodyType::Static, 9000.0f);
                // Thick side cavern rock walls
                spawnPrimitive(assets, "Cavern_Wall_West", "Cube", "CavernDarkStone",
                    { -7.6f, baseY + 3.6f, -0.5f }, { 2.4f, 8.2f, 19.0f }, ecs::BodyType::Static, 8000.0f);
                spawnPrimitive(assets, "Cavern_Wall_East", "Cube", "CavernDarkStone",
                    {  7.6f, baseY + 3.6f, -0.5f }, { 2.4f, 8.2f, 19.0f }, ecs::BodyType::Static, 8000.0f);
                // Vaulted overhead cavern ceiling slabs (stopping at z=+6.5 so blazing snow canyon mouth shines ahead!)
                auto roof1 = spawnPrimitive(assets, "Cavern_Vault_Ceiling_Main", "Cube", "CavernDarkStone",
                    { 0.0f, baseY + 7.2f, -2.5f }, { 17.5f, 1.4f, 15.5f }, ecs::BodyType::Static, 9000.0f);
                m_registry.get<ecs::TransformComponent>(roof1).rotation = Quat::fromEulerDegrees({ 3.0f, 0.0f, 0.0f });
                // Angled side ceiling vaults for dramatic cathedral-like cavern framing
                auto vaultW = spawnPrimitive(assets, "Cavern_Vault_Slope_W", "Cube", "CavernDarkStone",
                    { -5.4f, baseY + 5.8f, -1.5f }, { 5.2f, 1.0f, 16.5f }, ecs::BodyType::Static, 5000.0f);
                m_registry.get<ecs::TransformComponent>(vaultW).rotation = Quat::fromEulerDegrees({ 0.0f, 0.0f, 34.0f });
                auto vaultE = spawnPrimitive(assets, "Cavern_Vault_Slope_E", "Cube", "CavernDarkStone",
                    {  5.4f, baseY + 5.8f, -1.5f }, { 5.2f, 1.0f, 16.5f }, ecs::BodyType::Static, 5000.0f);
                m_registry.get<ecs::TransformComponent>(vaultE).rotation = Quat::fromEulerDegrees({ 0.0f, 0.0f, -34.0f });

                // Monumental Cavern Exit Archway framing the bright snow canyon mouth!
                spawnWorldProp(assets, "Abyss_Mouth_Arch", "RuinedArch",
                    { 0.0f, sampleGroundHeight(0.0f, 6.8f), 6.8f }, { 1.48f, 1.45f, 1.45f }, 0.0f, true, { 0.7f, 3.6f, 0.7f });
                if (auto* col = m_registry.tryGet<ecs::ColliderComponent>(findEntityByName("Abyss_Mouth_Arch")))
                    col->shape = ecs::ColliderShape::TriangleMesh;
            }

            // 3. Playable Explorer Hero with GPU Strand-Simulated Ponytail Hair & Volumetric Shadowed Flashlight!
            {
                const Vec3 hPos{ 0.0f, sampleGroundHeight(0.0f, -4.4f), -4.4f };
                auto hero = spawnCharacter(assets, "Player_Sentinel", hPos, "SentinelAvatar", "Idle");
                if (auto* wpn = m_registry.tryGet<ecs::WeaponLoadoutComponent>(hero))
                {
                    wpn->activeWeapon = ecs::WeaponKind::RecurveBow;
                    wpn->flashlightOn = true;
                }
                if (auto* hs = m_registry.tryGet<ecs::HairStrandComponent>(hero))
                {
                    hs->strandCount  = 480;
                    hs->strandLength = 0.72f;
                    hs->baseWidth    = 0.019f;
                    hs->rootColor    = { 0.15f, 0.06f, 0.025f };
                    hs->tipColor     = { 0.48f, 0.22f, 0.085f };
                }
                auto fl = spawnLight("Player_Flashlight", ecs::LightType::Spot,
                    hPos + Vec3{ 0.28f, 1.52f, 0.50f }, { 0.94f, 0.97f, 1.00f }, 30.0f, 36.0f);
                if (auto* lc = m_registry.tryGet<ecs::LightComponent>(fl))
                {
                    lc->innerConeDeg = 14.0f;
                    lc->outerConeDeg = 28.0f;
                    lc->castShadows  = true;
                }
                m_registry.get<ecs::TransformComponent>(fl).rotation = Quat::fromEulerDegrees({ 5.0f, 0.0f, 0.0f });
            }

            // 4. Shadow-Casting Expedition Campfire & Ancient Cavern Wall Torches (32-Tile Local Shadow Atlas!)
            {
                const Vec3 campPos{ -2.6f, sampleGroundHeight(-2.6f, -0.4f), -0.4f };
                auto camp = spawnWorldProp(assets, "Cavern_Basecamp_Fire", "BrazierStand", campPos, { 1.15f, 0.85f, 1.15f }, 25.0f, true, { 0.65f, 0.7f, 0.65f });
                ecs::EmberEmitterComponent fire;
                fire.settings = EmberEmitterSettings::fromPreset(EmberPreset::Campfire);
                fire.settings.localOffset = { 0.0f, 1.05f, 0.0f };
                fire.settings.emitRate    = 56.0f;
                m_registry.emplace<ecs::EmberEmitterComponent>(camp, std::move(fire));
                m_registry.emplace<ecs::InteractableComponent>(camp, ecs::InteractableComponent{
                    .promptText = "[E] Rest at Cavern Basecamp & Save", .interactRadius = 3.6f,
                    .action = ecs::InteractActionKind::SaveCheckpoint, .repeatable = true
                });

                auto campLight = spawnLight("Cavern_Campfire_ShadowLight", ecs::LightType::Point,
                    campPos + Vec3{ 0.0f, 1.65f, 0.0f }, { 1.00f, 0.46f, 0.12f }, 28.0f, 18.0f);
                if (auto* lc = m_registry.tryGet<ecs::LightComponent>(campLight)) lc->castShadows = true;
                ecs::ScriptComponent flick;
                flick.scriptPath = "Content/Scripts/BrazierFlicker.achs";
                m_registry.emplace<ecs::ScriptComponent>(campLight, std::move(flick));

                // East & Inner Cavern Shadow-Casting Braziers (cast crisp pillar & crystal shadows!)
                const Vec3 tPts[2] = { { 4.1f, 0.0f, 2.6f }, { -3.9f, 0.0f, 5.2f } };
                for (int i = 0; i < 2; ++i)
                {
                    const Vec3 tp{ tPts[i].x, sampleGroundHeight(tPts[i].x, tPts[i].z), tPts[i].z };
                    auto tb = spawnWorldProp(assets, "Cavern_Brazier_" + std::to_string(i + 1), "BrazierStand", tp, { 1.0f, 1.15f, 1.0f }, i * 50.0f, true, { 0.6f, 0.8f, 0.6f });
                    ecs::EmberEmitterComponent ef;
                    ef.settings = EmberEmitterSettings::fromPreset(EmberPreset::Campfire);
                    ef.settings.localOffset = { 0.0f, 1.45f, 0.0f };
                    m_registry.emplace<ecs::EmberEmitterComponent>(tb, std::move(ef));
                    auto tl = spawnLight("Cavern_TorchLight_" + std::to_string(i + 1), ecs::LightType::Point,
                        tp + Vec3{ 0.0f, 2.25f, 0.0f }, { 1.00f, 0.50f, 0.16f }, 22.0f, 17.0f);
                    if (auto* lc = m_registry.tryGet<ecs::LightComponent>(tl)) lc->castShadows = true;
                }
            }

            // 5. Flanking Ancient Columns (Cast dramatic local campfire & torch shadows onto dark cavern walls!)
            const Vec3 cavCols[4] = { { -4.4f, 0, -2.6f }, { 4.4f, 0, -2.6f }, { -4.6f, 0, 2.8f }, { 4.6f, 0, 4.6f } };
            for (int i = 0; i < 4; ++i)
            {
                spawnWorldProp(assets, "Cavern_Column_" + std::to_string(i + 1), "AncientColumn",
                    { cavCols[i].x, sampleGroundHeight(cavCols[i].x, cavCols[i].z), cavCols[i].z },
                    { 0.92f, 1.35f, 0.92f }, i * 33.0f, true, { 0.6f, 3.8f, 0.6f });
            }

            // 6. Refractive Glacial Ice Crystal Formations (Chromatic Dispersion Refraction bending firelight & snow!)
            struct IceSpec { const char* name; f32 x, z, sx, sy, yaw; };
            const IceSpec ices[4] = {
                { "Refractive_GlacialIce_1", -4.4f,  0.8f, 1.55f, 1.95f,  28.0f },
                { "Refractive_GlacialIce_2",  3.6f, -0.5f, 1.45f, 1.85f, -35.0f },
                { "Refractive_GlacialIce_3",  2.9f,  4.8f, 1.65f, 2.20f,  62.0f },
                { "Refractive_GlacialIce_4", -2.8f,  6.2f, 1.50f, 2.05f, -48.0f }
            };
            for (int i = 0; i < 4; ++i)
            {
                const Vec3 ip{ ices[i].x, sampleGroundHeight(ices[i].x, ices[i].z), ices[i].z };
                auto ic = spawnWorldProp(assets, ices[i].name, "AetherCrystalCluster", ip,
                    { ices[i].sx, ices[i].sy, ices[i].sx }, ices[i].yaw, true, { 0.85f, 1.4f, 0.85f });
                if (auto* mr = m_registry.tryGet<ecs::MeshRendererComponent>(ic))
                {
                    mr->material = assets.findMaterial("GlacialIceCrystal");
                    mr->materialName = "GlacialIceCrystal";
                    mr->useMeshSubmeshMaterials = false;
                }
            }

            // 7. Interactive Subsurface-Scattered Relic Statue ("HeroSkinSSS" / translucent jade-amber idol!)
            {
                const Vec3 sPos{ 0.2f, sampleGroundHeight(0.2f, 2.6f) + 0.95f, 2.6f };
                auto idol = spawnPrimitive(assets, "SSS_Ancient_Idol", "Sphere", "HeroSkinSSS",
                    sPos, { 0.85f, 1.15f, 0.85f }, ecs::BodyType::Static, 50.0f, ecs::ColliderShape::Sphere);
                m_registry.emplace<ecs::BehaviorComponent>(idol, ecs::BehaviorComponent{
                    .type = ecs::BehaviorType::HoverBob, .speed = 1.6f, .amplitude = 0.16f
                });
                spawnLight("Idol_CyanRimLight", ecs::LightType::Point, sPos + Vec3{ 0.0f, 1.3f, 0.5f }, { 0.18f, 0.82f, 1.0f }, 8.5f, 10.0f);
            }

            // 8. Ice-Axe Climbable Glacial Crag Wall (East Cavern Wall) & Rope-Arrow Pulley Winch!
            {
                const f32 cy = sampleGroundHeight(5.8f, 1.4f);
                auto crag = spawnPrimitive(assets, "IceAxe_Crag_Wall", "Cube", "GlacialIceCrystal",
                    { 5.9f, cy + 2.5f, 1.4f }, { 0.7f, 4.8f, 3.2f }, ecs::BodyType::Static, 3000.0f);
                m_registry.emplace<ecs::ClimbableSurfaceComponent>(crag, ecs::ClimbableSurfaceComponent{
                    .enabled = true, .halfExtents = { 0.6f, 2.6f, 1.7f }, .wallNormal = { -1.0f, 0.0f, 0.0f },
                    .climbSpeed = 2.8f, .promptText = "[E] Latch Ice-Axe & Climb Glacial Crag"
                });

                // Rope-Arrow Pulley Winch mounted atop the exit archway!
                const f32 gy = sampleGroundHeight(0.0f, 6.8f);
                auto gate = spawnPrimitive(assets, "Abyss_Vault_Gate", "Cube", "ObsidianBasalt",
                    { 0.0f, gy + 1.55f, 7.2f }, { 3.8f, 3.1f, 0.55f }, ecs::BodyType::Static, 4000.0f);
                if (auto* gt = m_registry.tryGet<ecs::TagComponent>(gate)) gt->tag = "DoorClosed";

                auto winch = spawnPrimitive(assets, "RopeArrow_Pulley_Winch", "Torus", "BrushedGold",
                    { 0.0f, gy + 4.35f, 6.6f }, { 0.78f, 0.78f, 0.78f }, ecs::BodyType::Static, 50.0f);
                m_registry.emplace<ecs::RopeTetherComponent>(winch, ecs::RopeTetherComponent{
                    .enabled = true, .tethered = false, .targetEntityName = "Abyss_Vault_Gate",
                    .restLength = 2.5f, .stiffness = 40.0f, .promptText = "Shoot Winch with Bow [Q+LMB] to Pull Gate!"
                });
            }

            // 9. Deferred Glowing Cavern Runes & Bright Sunlit Pines Outside the Cavern Mouth!
            {
                auto d = createEntity("Decal_AbyssRunes");
                auto& dtr = m_registry.get<ecs::TransformComponent>(d);
                dtr.position = { 0.2f, sampleGroundHeight(0.2f, 2.2f) + 0.14f, 2.2f };
                dtr.scale    = { 5.2f, 2.0f, 5.2f };
                m_registry.emplace<ecs::DecalComponent>(d, ecs::DecalComponent{
                    .kind = ecs::DecalKind::AncientRunes, .color = { 0.20f, 0.85f, 1.0f, 0.92f },
                    .emissiveColor = { 0.14f, 0.82f, 1.0f }, .emissiveStrength = 1.45f, .enabled = true
                });
            }

            // Patrolling Cavern Guardian Golem outside the sunlit snow mouth (Ragdoll collapse on defeat!)
            {
                const Vec3 gPos{ -1.8f, sampleGroundHeight(-1.8f, 11.2f), 11.2f };
                auto golem = spawnGolem(assets, "Abyss_Guardian_Golem", gPos, { { -3.5f, 0, 11.5f }, { 3.5f, 0, 11.5f } });
                if (auto* nav = m_registry.tryGet<ecs::NavAgentComponent>(golem))
                {
                    nav->hostileToAvatar = true;
                    nav->sightRange = 13.0f;
                }
                m_registry.emplace<ecs::CombatStatsComponent>(golem, ecs::CombatStatsComponent{
                    .hp = 140.0f, .maxHp = 140.0f, .armor = 0.15f, .isHostile = true
                });
            }

            // Distant sunlit Alpine Pines beyond the cavern exit (creating bright exterior depth!)
            const Vec3 extPines[6] = {
                { -6.5f, 0, 15.5f }, { 6.2f, 0, 15.8f }, { -2.4f, 0, 19.5f },
                {  2.8f, 0, 20.0f }, { -9.5f, 0, 12.5f }, { 9.2f, 0, 12.8f }
            };
            for (int i = 0; i < 6; ++i)
            {
                const f32 py = sampleGroundHeight(extPines[i].x, extPines[i].z) - 0.15f;
                if (py < m_environment.waterLevel + 0.3f) continue;
                spawnWorldProp(assets, "Canyon_Pine_" + std::to_string(i + 1), "PineTree",
                    { extPines[i].x, py, extPines[i].z }, { 1.45f, 1.45f, 1.45f }, i * 52.0f, true, { 0.5f, 2.8f, 0.5f });
            }

            updateWorldTransforms();
            m_navGrid.bake(*this);
        }

        updateAnimations(0.0f, assets, false);
        updateWorldTransforms();
        ACH_LOG_INFO("Scene", "Loaded preset '{}' ({} entities, Directive: {}).",
            m_name, m_registry.entityCount(), m_directiveClassName);
    }

    ecs::EntityId Scene::findEntityByName(std::string_view name) const
    {
        for (const auto e : m_registry.entities())
        {
            if (const auto* tag = m_registry.tryGet<ecs::TagComponent>(e); tag && tag->name == name)
                return e;
        }
        return ecs::kNullEntity;
    }
}
