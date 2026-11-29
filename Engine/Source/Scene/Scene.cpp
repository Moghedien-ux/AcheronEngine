#include <Acheron/Scene/Scene.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/PhysicsWorld.h>
#include <algorithm>
#include <cmath>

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

    void Scene::updateNavAgents(f32 deltaTime)
    {
        if (!m_navGrid.baked) m_navGrid.bake(*this);

        m_registry.each<ecs::TransformComponent, ecs::NavAgentComponent>(
            [&](ecs::EntityId e, ecs::TransformComponent& tr, ecs::NavAgentComponent& nav) {
                const auto* tag = m_registry.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !nav.enabled || nav.waypoints.empty()) return;

                nav.repathTimer -= deltaTime;
                const Vec3 goal = nav.waypoints[nav.currentWaypoint % nav.waypoints.size()];
                if (nav.activePath.empty() || nav.repathTimer <= 0.0f)
                {
                    nav.activePath  = m_navGrid.findPath(tr.position, goal);
                    nav.pathIndex   = 0;
                    nav.repathTimer = 1.6f;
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
                        if (nav.pathIndex >= nav.activePath.size())
                        {
                            if (nav.loopWaypoints)
                            {
                                nav.currentWaypoint = (nav.currentWaypoint + 1) % nav.waypoints.size();
                                nav.repathTimer = 0.0f;
                            }
                        }
                    }
                    else
                    {
                        const Vec3 dir = diff / dist;
                        tr.position += dir * (nav.moveSpeed * deltaTime);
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
        m_environment = EnvironmentSettings{};

        if (preset == ScenePreset::PbrShowcase)
        {
            // =================================================================
            // PRESET 0: CITADEL HIGHLAND VALLEY — Flagship AAA Open-World Showcase
            // =================================================================
            m_name = "Citadel Highland Valley";
            setDirectiveClass("FreeRoamDirective");
            m_environment.sunAzimuthDeg    = 32.0f;
            m_environment.sunElevationDeg  = 24.0f; // Golden cinematic low-angle sunlight + crisp long shadows & god-rays!
            m_environment.sunColor         = { 1.00f, 0.90f, 0.72f };
            m_environment.sunIntensity     = 4.4f;
            m_environment.skyZenith        = { 0.07f, 0.22f, 0.56f };
            m_environment.skyHorizon       = { 0.68f, 0.76f, 0.86f };
            m_environment.groundBounce     = { 0.16f, 0.18f, 0.14f };
            m_environment.ambientIblStrength = 0.72f;
            m_environment.fogStart         = 34.0f;
            m_environment.fogDensity       = 0.0065f;
            m_environment.cloudCoverage    = 0.58f;
            m_environment.cloudSpeed       = 1.0f;
            m_environment.windStrength     = 1.0f;
            m_environment.waterLevel       = -1.55f;

            // 1. Editable 129x129 Sculpted Landscape Terrain (4-layer triplanar splatting!)
            m_landscape.generateCitadelValley(1337);
            m_landscape.rebuildAndUpload(assets, "CitadelLandscape");
            {
                auto terr = createEntity("Citadel_Landscape");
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

            m_landscape.generateAlpinePeaks(2026);
            m_landscape.rebuildAndUpload(assets, "CitadelLandscape");
            auto terr = createEntity("Alpine_Landscape");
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
