#include <Acheron/Physics/PhysicsWorld.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Scene/Scene.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace acheron
{
    namespace
    {
        struct Mat3
        {
            f32 m[3][3]{};

            static Mat3 fromQuat(const Quat& q) noexcept
            {
                const Mat4 r = Mat4::rotation(q);
                Mat3 out;
                out.m[0][0] = r.m._11; out.m[0][1] = r.m._12; out.m[0][2] = r.m._13;
                out.m[1][0] = r.m._21; out.m[1][1] = r.m._22; out.m[1][2] = r.m._23;
                out.m[2][0] = r.m._31; out.m[2][1] = r.m._32; out.m[2][2] = r.m._33;
                return out;
            }

            // World-space inverse inertia tensor for row-major rotation basis rows (axes X, Y, Z)
            static Mat3 worldInvInertia(const Quat& q, const Vec3& localInvI) noexcept
            {
                const Vec3 ax = q.rotate(Vec3::unitX());
                const Vec3 ay = q.rotate(Vec3::unitY());
                const Vec3 az = q.rotate(Vec3::unitZ());
                Mat3 out;
                for (int r = 0; r < 3; ++r)
                {
                    for (int c = 0; c < 3; ++c)
                    {
                        out.m[r][c] = ax[r] * ax[c] * localInvI.x
                                    + ay[r] * ay[c] * localInvI.y
                                    + az[r] * az[c] * localInvI.z;
                    }
                }
                return out;
            }

            Vec3 mul(const Vec3& v) const noexcept
            {
                return {
                    m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
                    m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                    m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z
                };
            }
        };

        struct Obb
        {
            Vec3 center;
            Vec3 axes[3];
            Vec3 halfExtents;
        };

        Obb makeObb(const ecs::TransformComponent& tr, const ecs::ColliderComponent& col) noexcept
        {
            Obb b;
            b.center      = tr.worldPosition + tr.worldRotation.rotate(col.offset * tr.worldScale);
            b.axes[0]     = tr.worldRotation.rotate(Vec3::unitX()).normalized();
            b.axes[1]     = tr.worldRotation.rotate(Vec3::unitY()).normalized();
            b.axes[2]     = tr.worldRotation.rotate(Vec3::unitZ()).normalized();
            b.halfExtents = {
                std::abs(col.halfExtents.x * tr.worldScale.x),
                std::abs(col.halfExtents.y * tr.worldScale.y),
                std::abs(col.halfExtents.z * tr.worldScale.z)
            };
            return b;
        }

        f32 scaledRadius(const ecs::TransformComponent& tr, const ecs::ColliderComponent& col) noexcept
        {
            const f32 maxS = (std::max)({ std::abs(tr.worldScale.x), std::abs(tr.worldScale.y), std::abs(tr.worldScale.z) });
            return col.radius * maxS;
        }

        AABB computeBroadphaseAabb(const ecs::TransformComponent& tr, const ecs::ColliderComponent& col) noexcept
        {
            if (col.shape == ecs::ColliderShape::Sphere)
            {
                const Vec3 c = tr.worldPosition + tr.worldRotation.rotate(col.offset * tr.worldScale);
                const f32 r = scaledRadius(tr, col);
                return { c - Vec3(r), c + Vec3(r) };
            }
            if (col.shape == ecs::ColliderShape::Capsule)
            {
                const Vec3 c = tr.worldPosition + tr.worldRotation.rotate(col.offset * tr.worldScale);
                const f32 r = scaledRadius(tr, col);
                const f32 hh = col.height * 0.5f * std::abs(tr.worldScale.y) + r;
                const Vec3 ext{ hh, hh, hh };
                return { c - ext, c + ext };
            }
            const Obb b = makeObb(tr, col);
            Vec3 ext{ 0.0f };
            for (int a = 0; a < 3; ++a)
            {
                ext.x += std::abs(b.axes[a].x) * b.halfExtents[a];
                ext.y += std::abs(b.axes[a].y) * b.halfExtents[a];
                ext.z += std::abs(b.axes[a].z) * b.halfExtents[a];
            }
            return { b.center - ext, b.center + ext };
        }

        bool aabbOverlap(const AABB& a, const AABB& b) noexcept
        {
            return (a.min.x <= b.max.x && a.max.x >= b.min.x) &&
                   (a.min.y <= b.max.y && a.max.y >= b.min.y) &&
                   (a.min.z <= b.max.z && a.max.z >= b.min.z);
        }

        f32 projectObb(const Obb& b, const Vec3& axis) noexcept
        {
            return std::abs(Vec3::dot(axis, b.axes[0])) * b.halfExtents.x
                 + std::abs(Vec3::dot(axis, b.axes[1])) * b.halfExtents.y
                 + std::abs(Vec3::dot(axis, b.axes[2])) * b.halfExtents.z;
        }

        Vec3 supportPointObb(const Obb& b, const Vec3& dir) noexcept
        {
            Vec3 p = b.center;
            p += b.axes[0] * (Vec3::dot(dir, b.axes[0]) >= 0.0f ? b.halfExtents.x : -b.halfExtents.x);
            p += b.axes[1] * (Vec3::dot(dir, b.axes[1]) >= 0.0f ? b.halfExtents.y : -b.halfExtents.y);
            p += b.axes[2] * (Vec3::dot(dir, b.axes[2]) >= 0.0f ? b.halfExtents.z : -b.halfExtents.z);
            return p;
        }

        // Full 15-axis Separating Axis Theorem for OBB vs OBB
        bool intersectObbObb(const Obb& a, const Obb& b, Vec3& outNormal, f32& outPen, Vec3& outPoint) noexcept
        {
            const Vec3 d = b.center - a.center;
            f32 minPen = 1e9f;
            Vec3 bestAxis{ 0.0f, 1.0f, 0.0f };
            int bestIndex = -1;

            auto testAxis = [&](Vec3 axis, int idx) -> bool {
                const f32 lenSq = axis.lengthSq();
                if (lenSq < 1e-8f) return true;
                axis = axis / std::sqrt(lenSq);

                const f32 dist = std::abs(Vec3::dot(d, axis));
                const f32 pen  = projectObb(a, axis) + projectObb(b, axis) - dist;
                if (pen <= 0.0f) return false;

                // Slight preference for face axes (0..5) over edge-edge axes (6..14) for stacking stability
                const f32 bias = (idx >= 6) ? 1.04f : 1.0f;
                if (pen * bias < minPen)
                {
                    minPen = pen;
                    bestAxis = (Vec3::dot(d, axis) < 0.0f) ? -axis : axis;
                    bestIndex = idx;
                }
                return true;
            };

            for (int i = 0; i < 3; ++i) if (!testAxis(a.axes[i], i)) return false;
            for (int i = 0; i < 3; ++i) if (!testAxis(b.axes[i], 3 + i)) return false;
            for (int i = 0; i < 3; ++i)
            {
                for (int j = 0; j < 3; ++j)
                {
                    if (!testAxis(Vec3::cross(a.axes[i], b.axes[j]), 6 + i * 3 + j)) return false;
                }
            }

            if (bestIndex < 0) return false;

            outNormal = bestAxis; // Points from A to B
            outPen = minPen;

            // Compute contact point using support vertices
            const Vec3 ptA = supportPointObb(a,  bestAxis);
            const Vec3 ptB = supportPointObb(b, -bestAxis);
            outPoint = (bestIndex < 3) ? ptB : ((bestIndex < 6) ? ptA : (ptA + ptB) * 0.5f);
            return true;
        }

        bool intersectSphereObb(const Vec3& sCenter, f32 sRadius, const Obb& box,
                                Vec3& outNormalSphereToBox, f32& outPen, Vec3& outPoint) noexcept
        {
            const Vec3 rel = sCenter - box.center;
            Vec3 closest = box.center;
            for (int i = 0; i < 3; ++i)
            {
                const f32 proj = std::clamp(Vec3::dot(rel, box.axes[i]), -box.halfExtents[i], box.halfExtents[i]);
                closest += box.axes[i] * proj;
            }

            const Vec3 diff = sCenter - closest;
            const f32 distSq = diff.lengthSq();
            if (distSq >= sRadius * sRadius) return false;

            const f32 dist = std::sqrt(distSq);
            if (dist > 1e-5f)
            {
                outNormalSphereToBox = -(diff / dist); // Points from sphere to box
                outPen = sRadius - dist;
                outPoint = closest;
            }
            else
            {
                // Sphere center inside box — push out along shallowest box axis
                f32 minDist = 1e9f;
                Vec3 n = box.axes[1];
                for (int i = 0; i < 3; ++i)
                {
                    const f32 proj = Vec3::dot(rel, box.axes[i]);
                    const f32 toFace = box.halfExtents[i] - std::abs(proj);
                    if (toFace < minDist)
                    {
                        minDist = toFace;
                        n = (proj >= 0.0f) ? -box.axes[i] : box.axes[i];
                    }
                }
                outNormalSphereToBox = n;
                outPen = sRadius + minDist;
                outPoint = sCenter;
            }
            return true;
        }
    }

    PhysicsWorld::PhysicsWorld(EventBus& eventBus) : m_eventBus(eventBus) {}

    void PhysicsWorld::recalculateInertia(ecs::RigidBodyComponent& rb, const ecs::ColliderComponent& col, const Vec3& scale)
    {
        if (rb.type != ecs::BodyType::Dynamic || rb.freezeRotation)
        {
            rb.localInertia    = Vec3::zero();
            rb.localInvInertia = Vec3::zero();
            return;
        }

        const f32 m = (std::max)(0.01f, rb.mass);
        if (col.shape == ecs::ColliderShape::Sphere)
        {
            const f32 maxS = (std::max)({ std::abs(scale.x), std::abs(scale.y), std::abs(scale.z) });
            const f32 r = (std::max)(0.05f, col.radius * maxS);
            const f32 iVal = 0.4f * m * r * r;
            rb.localInertia = { iVal, iVal, iVal };
        }
        else if (col.shape == ecs::ColliderShape::Capsule)
        {
            const f32 r = (std::max)(0.05f, col.radius * (std::max)(std::abs(scale.x), std::abs(scale.z)));
            const f32 h = (std::max)(0.1f, col.height * std::abs(scale.y) + 2.0f * r);
            const f32 ix = m * (3.0f * r * r + h * h) / 12.0f;
            const f32 iy = 0.5f * m * r * r;
            rb.localInertia = { ix, iy, ix };
        }
        else
        {
            const f32 sx = (std::max)(0.05f, col.halfExtents.x * 2.0f * std::abs(scale.x));
            const f32 sy = (std::max)(0.05f, col.halfExtents.y * 2.0f * std::abs(scale.y));
            const f32 sz = (std::max)(0.05f, col.halfExtents.z * 2.0f * std::abs(scale.z));
            rb.localInertia = {
                (1.0f / 12.0f) * m * (sy * sy + sz * sz),
                (1.0f / 12.0f) * m * (sx * sx + sz * sz),
                (1.0f / 12.0f) * m * (sx * sx + sy * sy)
            };
        }

        rb.localInvInertia = {
            1.0f / (std::max)(1e-4f, rb.localInertia.x),
            1.0f / (std::max)(1e-4f, rb.localInertia.y),
            1.0f / (std::max)(1e-4f, rb.localInertia.z)
        };
    }

    void PhysicsWorld::step(Scene& scene, f32 deltaTime)
    {
        ACH_PROFILE_SCOPE("Physics");
        m_accumulator = (std::min)(m_accumulator + std::clamp(deltaTime, 0.0f, 0.1f), kFixedDt * static_cast<f32>(kMaxSubsteps));

        u32 substeps = 0;
        while (m_accumulator >= kFixedDt && substeps < kMaxSubsteps)
        {
            stepFixed(scene, kFixedDt);
            m_accumulator -= kFixedDt;
            ++substeps;
        }
        m_stats.substepsLastFrame = substeps;
    }

    void PhysicsWorld::stepFixed(Scene& scene, f32 dt)
    {
        auto& reg = scene.registry();
        const Vec3 gravity = scene.environment().gravity;

        u32 activeCount = 0;
        u32 sleepCount  = 0;

        // 1. Force & Velocity Integration (Symplectic Euler + Quaternion Angular Integration)
        reg.each<ecs::TransformComponent, ecs::RigidBodyComponent>([&](ecs::EntityId e, auto& tr, auto& rb) {
            const auto* tag = reg.tryGet<ecs::TagComponent>(e);
            if (tag && !tag->active) return;

            if (const auto* col = reg.tryGet<ecs::ColliderComponent>(e))
            {
                recalculateInertia(rb, *col, tr.scale);
            }

            if (rb.type != ecs::BodyType::Dynamic) return;
            rb.invMass = 1.0f / (std::max)(0.01f, rb.mass);

            if (rb.sleeping)
            {
                ++sleepCount;
                rb.forceAccum  = Vec3::zero();
                rb.torqueAccum = Vec3::zero();
                return;
            }
            ++activeCount;

            if (rb.useGravity)
            {
                rb.forceAccum += gravity * rb.mass;
            }

            // Linear integration
            rb.velocity += (rb.forceAccum * rb.invMass) * dt;
            rb.velocity *= (std::max)(0.0f, 1.0f - rb.linearDamping * dt);
            tr.position += rb.velocity * dt;

            // Angular integration via World-Space Inertia Tensor & Quaternion derivative
            if (!rb.freezeRotation)
            {
                const Mat3 invI = Mat3::worldInvInertia(tr.rotation, rb.localInvInertia);
                rb.angularVelocity += invI.mul(rb.torqueAccum) * dt;
                rb.angularVelocity *= (std::max)(0.0f, 1.0f - rb.angularDamping * dt);

                const Quat wq{ rb.angularVelocity.x, rb.angularVelocity.y, rb.angularVelocity.z, 0.0f };
                const Quat dq = wq * tr.rotation;
                tr.rotation.x += 0.5f * dq.x * dt;
                tr.rotation.y += 0.5f * dq.y * dt;
                tr.rotation.z += 0.5f * dq.z * dt;
                tr.rotation.w += 0.5f * dq.w * dt;
                tr.rotation = tr.rotation.normalized();
            }

            rb.forceAccum  = Vec3::zero();
            rb.torqueAccum = Vec3::zero();
        });

        scene.updateWorldTransforms();

        // 2. Broadphase & Narrowphase Contact Generation
        std::vector<Contact> contacts;
        contacts.reserve(128);
        generateContacts(scene, contacts);

        // 3. Iterative Sequential Impulse Solver + Positional Stabilization
        solveContacts(scene, contacts, dt);

        // 4. Sleep check for resting stability
        reg.each<ecs::TransformComponent, ecs::RigidBodyComponent>([&](ecs::EntityId e, auto&, auto& rb) {
            const auto* tag = reg.tryGet<ecs::TagComponent>(e);
            if ((tag && !tag->active) || rb.type != ecs::BodyType::Dynamic || rb.sleeping) return;

            if (rb.velocity.lengthSq() < 0.0025f && rb.angularVelocity.lengthSq() < 0.004f)
            {
                rb.sleepTimer += dt;
                if (rb.sleepTimer > 0.65f)
                {
                    rb.sleeping = true;
                    rb.velocity = Vec3::zero();
                    rb.angularVelocity = Vec3::zero();
                }
            }
            else
            {
                rb.sleepTimer = 0.0f;
            }
        });

        scene.updateWorldTransforms();

        m_stats.activeBodies   = activeCount;
        m_stats.sleepingBodies = sleepCount;
        m_stats.contactCount   = static_cast<u32>(contacts.size());
    }

    void PhysicsWorld::generateContacts(Scene& scene, std::vector<Contact>& contacts)
    {
        auto& reg = scene.registry();
        struct BodyEntry
        {
            ecs::EntityId id;
            ecs::TransformComponent* tr;
            ecs::RigidBodyComponent* rb;
            ecs::ColliderComponent* col;
            AABB aabb;
        };

        std::vector<BodyEntry> bodies;
        bodies.reserve(reg.entityCount());

        reg.each<ecs::TransformComponent, ecs::RigidBodyComponent, ecs::ColliderComponent>(
            [&](ecs::EntityId e, auto& tr, auto& rb, auto& col) {
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if (tag && !tag->active) return;
                if (col.isTrigger) return;
                bodies.push_back({ e, &tr, &rb, &col, computeBroadphaseAabb(tr, col) });
            });

        // Ground Plane & Sculpted Heightfield Terrain Contacts
        if (scene.environment().groundPlaneEnabled || scene.landscape().active)
        {
            const bool useLandscape = scene.landscape().active;
            const f32 flatY = scene.environment().groundPlaneY;

            auto sampleSurface = [&](f32 x, f32 z) -> std::pair<f32, Vec3> {
                if (useLandscape) return { scene.landscape().sampleHeight(x, z), -scene.landscape().sampleNormal(x, z) };
                return { flatY, Vec3{ 0.0f, -1.0f, 0.0f } };
            };

            for (auto& b : bodies)
            {
                if (b.rb->type != ecs::BodyType::Dynamic || b.rb->sleeping) continue;

                if (b.col->shape == ecs::ColliderShape::Sphere)
                {
                    const Vec3 c = b.tr->worldPosition + b.tr->worldRotation.rotate(b.col->offset * b.tr->worldScale);
                    const f32 r = scaledRadius(*b.tr, *b.col);
                    const auto [gY, nIn] = sampleSurface(c.x, c.z);
                    const f32 pen = gY - (c.y - r);
                    if (pen > 0.0f)
                    {
                        contacts.push_back({ b.id, ecs::kNullEntity, { c.x, gY, c.z }, nIn, pen, b.rb->restitution, b.rb->friction });
                    }
                }
                else if (b.col->shape == ecs::ColliderShape::Capsule)
                {
                    const Vec3 c = b.tr->worldPosition + b.tr->worldRotation.rotate(b.col->offset * b.tr->worldScale);
                    const f32 r = scaledRadius(*b.tr, *b.col);
                    const Vec3 upAxis = b.tr->worldRotation.rotate(Vec3::unitY()).normalized();
                    const f32 hh = b.col->height * 0.5f * std::abs(b.tr->worldScale.y);
                    const Vec3 ends[2] = { c + upAxis * hh, c - upAxis * hh };
                    for (const auto& pt : ends)
                    {
                        const auto [gY, nIn] = sampleSurface(pt.x, pt.z);
                        const f32 pen = gY - (pt.y - r);
                        if (pen > 0.0f)
                        {
                            contacts.push_back({ b.id, ecs::kNullEntity, { pt.x, gY, pt.z }, nIn, pen, b.rb->restitution, b.rb->friction });
                        }
                    }
                }
                else // Box (check all 8 OBB vertices against exact heightfield surface!)
                {
                    const Obb obb = makeObb(*b.tr, *b.col);
                    for (int sx = -1; sx <= 1; sx += 2)
                    {
                        for (int sy = -1; sy <= 1; sy += 2)
                        {
                            for (int sz = -1; sz <= 1; sz += 2)
                            {
                                const Vec3 corner = obb.center
                                    + obb.axes[0] * (static_cast<f32>(sx) * obb.halfExtents.x)
                                    + obb.axes[1] * (static_cast<f32>(sy) * obb.halfExtents.y)
                                    + obb.axes[2] * (static_cast<f32>(sz) * obb.halfExtents.z);
                                const auto [gY, nIn] = sampleSurface(corner.x, corner.z);
                                const f32 pen = gY - corner.y;
                                if (pen > 0.0f)
                                {
                                    contacts.push_back({ b.id, ecs::kNullEntity, { corner.x, gY, corner.z },
                                        nIn, pen, b.rb->restitution, b.rb->friction });
                                }
                            }
                        }
                    }
                }
            }
        }

        // Body-vs-Body contacts
        for (usize i = 0; i < bodies.size(); ++i)
        {
            for (usize j = i + 1; j < bodies.size(); ++j)
            {
                auto& A = bodies[i];
                auto& B = bodies[j];

                const bool dynA = (A.rb->type == ecs::BodyType::Dynamic);
                const bool dynB = (B.rb->type == ecs::BodyType::Dynamic);
                if (!dynA && !dynB) continue;
                if ((!dynA || A.rb->sleeping) && (!dynB || B.rb->sleeping)) continue;
                if (!aabbOverlap(A.aabb, B.aabb)) continue;

                const f32 rest = (std::min)(A.rb->restitution, B.rb->restitution);
                const f32 fric = std::sqrt(A.rb->friction * B.rb->friction);

                auto shapeA = A.col->shape;
                auto shapeB = B.col->shape;

                // Treat Capsule approximately as a sphere at closest height or OBB for fast robust pair testing
                if (shapeA == ecs::ColliderShape::Sphere && shapeB == ecs::ColliderShape::Sphere)
                {
                    const Vec3 cA = A.tr->worldPosition + A.tr->worldRotation.rotate(A.col->offset * A.tr->worldScale);
                    const Vec3 cB = B.tr->worldPosition + B.tr->worldRotation.rotate(B.col->offset * B.tr->worldScale);
                    const f32 rA = scaledRadius(*A.tr, *A.col);
                    const f32 rB = scaledRadius(*B.tr, *B.col);
                    const Vec3 d = cB - cA;
                    const f32 distSq = d.lengthSq();
                    const f32 rSum = rA + rB;
                    if (distSq < rSum * rSum)
                    {
                        const f32 dist = std::sqrt(distSq);
                        const Vec3 n = (dist > 1e-5f) ? (d / dist) : Vec3::unitY();
                        const Vec3 pt = cA + n * rA;
                        contacts.push_back({ A.id, B.id, pt, n, rSum - dist, rest, fric });
                    }
                }
                else if (shapeA == ecs::ColliderShape::Sphere && shapeB != ecs::ColliderShape::Sphere)
                {
                    const Vec3 cA = A.tr->worldPosition + A.tr->worldRotation.rotate(A.col->offset * A.tr->worldScale);
                    const f32 rA = scaledRadius(*A.tr, *A.col);
                    const Obb obbB = makeObb(*B.tr, *B.col);
                    Vec3 n; f32 pen; Vec3 pt;
                    if (intersectSphereObb(cA, rA, obbB, n, pen, pt))
                    {
                        contacts.push_back({ A.id, B.id, pt, n, pen, rest, fric });
                    }
                }
                else if (shapeB == ecs::ColliderShape::Sphere && shapeA != ecs::ColliderShape::Sphere)
                {
                    const Vec3 cB = B.tr->worldPosition + B.tr->worldRotation.rotate(B.col->offset * B.tr->worldScale);
                    const f32 rB = scaledRadius(*B.tr, *B.col);
                    const Obb obbA = makeObb(*A.tr, *A.col);
                    Vec3 n; f32 pen; Vec3 pt;
                    if (intersectSphereObb(cB, rB, obbA, n, pen, pt))
                    {
                        contacts.push_back({ A.id, B.id, pt, -n, pen, rest, fric });
                    }
                }
                else
                {
                    const Obb obbA = makeObb(*A.tr, *A.col);
                    const Obb obbB = makeObb(*B.tr, *B.col);
                    Vec3 n; f32 pen; Vec3 pt;
                    if (intersectObbObb(obbA, obbB, n, pen, pt))
                    {
                        contacts.push_back({ A.id, B.id, pt, n, pen, rest, fric });
                    }
                }
            }
        }
    }

    void PhysicsWorld::solveContacts(Scene& scene, std::vector<Contact>& contacts, f32 /*dt*/)
    {
        auto& reg = scene.registry();
        if (contacts.empty()) return;

        // Wake up bodies involved in lively collisions
        for (const auto& c : contacts)
        {
            auto* rbA = reg.tryGet<ecs::RigidBodyComponent>(c.a);
            auto* rbB = c.b.isValid() ? reg.tryGet<ecs::RigidBodyComponent>(c.b) : nullptr;
            const f32 spdA = rbA ? rbA->velocity.lengthSq() : 0.0f;
            const f32 spdB = rbB ? rbB->velocity.lengthSq() : 0.0f;
            if (spdA > 0.08f || spdB > 0.08f)
            {
                if (rbA && rbA->type == ecs::BodyType::Dynamic) rbA->wake();
                if (rbB && rbB->type == ecs::BodyType::Dynamic) rbB->wake();
            }
        }

        // Iterative velocity impulse resolution (normal + Coulomb friction + angular)
        f32 maxImpactImpulse = 0.0f;
        Contact strongestContact{};

        for (u32 iter = 0; iter < kSolverIterations; ++iter)
        {
            for (const auto& c : contacts)
            {
                auto* trA = reg.tryGet<ecs::TransformComponent>(c.a);
                auto* rbA = reg.tryGet<ecs::RigidBodyComponent>(c.a);
                if (!trA || !rbA) continue;

                auto* trB = c.b.isValid() ? reg.tryGet<ecs::TransformComponent>(c.b) : nullptr;
                auto* rbB = c.b.isValid() ? reg.tryGet<ecs::RigidBodyComponent>(c.b) : nullptr;

                const f32 invMA = (rbA->type == ecs::BodyType::Dynamic) ? rbA->invMass : 0.0f;
                const f32 invMB = (rbB && rbB->type == ecs::BodyType::Dynamic) ? rbB->invMass : 0.0f;
                if (invMA + invMB <= 0.0f) continue;

                const Mat3 invIA = (invMA > 0.0f) ? Mat3::worldInvInertia(trA->rotation, rbA->localInvInertia) : Mat3{};
                const Mat3 invIB = (invMB > 0.0f && trB) ? Mat3::worldInvInertia(trB->rotation, rbB->localInvInertia) : Mat3{};

                const Vec3 rA = c.point - trA->worldPosition;
                const Vec3 rB = trB ? (c.point - trB->worldPosition) : Vec3::zero();

                const Vec3 vA = rbA->velocity + Vec3::cross(rbA->angularVelocity, rA);
                const Vec3 vB = rbB ? (rbB->velocity + Vec3::cross(rbB->angularVelocity, rB)) : Vec3::zero();
                const Vec3 rv = vB - vA;

                const f32 velAlongNormal = Vec3::dot(rv, c.normal);
                if (velAlongNormal > 0.0f) continue;

                const Vec3 rnA = Vec3::cross(rA, c.normal);
                const Vec3 rnB = Vec3::cross(rB, c.normal);
                const f32 angDenomA = (invMA > 0.0f) ? Vec3::dot(Vec3::cross(invIA.mul(rnA), rA), c.normal) : 0.0f;
                const f32 angDenomB = (invMB > 0.0f) ? Vec3::dot(Vec3::cross(invIB.mul(rnB), rB), c.normal) : 0.0f;
                const f32 invEffMass = invMA + invMB + angDenomA + angDenomB;
                if (invEffMass <= 1e-7f) continue;

                // Suppress micro-bouncing below resting velocity threshold
                const f32 e = (std::abs(velAlongNormal) < 0.85f) ? 0.0f : c.restitution;
                const f32 jn = -(1.0f + e) * velAlongNormal / invEffMass;
                const Vec3 impulseN = c.normal * jn;

                if (invMA > 0.0f)
                {
                    rbA->velocity -= impulseN * invMA;
                    if (!rbA->freezeRotation) rbA->angularVelocity -= invIA.mul(Vec3::cross(rA, impulseN));
                }
                if (invMB > 0.0f && rbB)
                {
                    rbB->velocity += impulseN * invMB;
                    if (!rbB->freezeRotation) rbB->angularVelocity += invIB.mul(Vec3::cross(rB, impulseN));
                }

                if (iter == 0 && jn > maxImpactImpulse)
                {
                    maxImpactImpulse = jn;
                    strongestContact = c;
                }

                // Coulomb Tangent Friction Impulse
                const Vec3 vA2 = rbA->velocity + Vec3::cross(rbA->angularVelocity, rA);
                const Vec3 vB2 = rbB ? (rbB->velocity + Vec3::cross(rbB->angularVelocity, rB)) : Vec3::zero();
                const Vec3 rv2 = vB2 - vA2;
                Vec3 tangent = rv2 - c.normal * Vec3::dot(rv2, c.normal);
                const f32 tLenSq = tangent.lengthSq();
                if (tLenSq > 1e-7f)
                {
                    tangent = tangent / std::sqrt(tLenSq);
                    const Vec3 rtA = Vec3::cross(rA, tangent);
                    const Vec3 rtB = Vec3::cross(rB, tangent);
                    const f32 tDenom = invMA + invMB
                        + ((invMA > 0.0f) ? Vec3::dot(Vec3::cross(invIA.mul(rtA), rA), tangent) : 0.0f)
                        + ((invMB > 0.0f) ? Vec3::dot(Vec3::cross(invIB.mul(rtB), rB), tangent) : 0.0f);
                    if (tDenom > 1e-7f)
                    {
                        f32 jt = -Vec3::dot(rv2, tangent) / tDenom;
                        const f32 maxF = jn * c.friction;
                        jt = std::clamp(jt, -maxF, maxF);
                        const Vec3 impulseT = tangent * jt;
                        if (invMA > 0.0f)
                        {
                            rbA->velocity -= impulseT * invMA;
                            if (!rbA->freezeRotation) rbA->angularVelocity -= invIA.mul(Vec3::cross(rA, impulseT));
                        }
                        if (invMB > 0.0f && rbB)
                        {
                            rbB->velocity += impulseT * invMB;
                            if (!rbB->freezeRotation) rbB->angularVelocity += invIB.mul(Vec3::cross(rB, impulseT));
                        }
                    }
                }
            }
        }

        // Positional Stabilization (percent-based with slop to prevent sinking without adding bounce)
        constexpr f32 kSlop    = 0.004f;
        constexpr f32 kPercent = 0.45f;
        for (const auto& c : contacts)
        {
            if (c.penetration <= kSlop) continue;
            auto* trA = reg.tryGet<ecs::TransformComponent>(c.a);
            auto* rbA = reg.tryGet<ecs::RigidBodyComponent>(c.a);
            if (!trA || !rbA) continue;
            auto* trB = c.b.isValid() ? reg.tryGet<ecs::TransformComponent>(c.b) : nullptr;
            auto* rbB = c.b.isValid() ? reg.tryGet<ecs::RigidBodyComponent>(c.b) : nullptr;

            const f32 invMA = (rbA->type == ecs::BodyType::Dynamic) ? rbA->invMass : 0.0f;
            const f32 invMB = (rbB && rbB->type == ecs::BodyType::Dynamic) ? rbB->invMass : 0.0f;
            const f32 totalInvM = invMA + invMB;
            if (totalInvM <= 0.0f) continue;

            const Vec3 corr = c.normal * ((c.penetration - kSlop) * kPercent / totalInvM);
            if (invMA > 0.0f) trA->position -= corr * invMA;
            if (invMB > 0.0f && trB) trB->position += corr * invMB;
        }

        if (maxImpactImpulse > 1.5f)
        {
            m_eventBus.publish(CollisionEvent{
                strongestContact.a.pack(),
                strongestContact.b.pack(),
                maxImpactImpulse,
                strongestContact.point.x, strongestContact.point.y, strongestContact.point.z
            });
        }
    }

    RaycastHit PhysicsWorld::raycast(
        const Scene& scene,
        const AssetManager& assets,
        const Ray& ray,
        ecs::EntityId ignoreEntity)
    {
        RaycastHit closest;
        const auto& reg = scene.registry();

        reg.each<ecs::TransformComponent>([&](ecs::EntityId e, const ecs::TransformComponent& tr) {
            if (e == ignoreEntity) return;
            const auto* tag = reg.tryGet<ecs::TagComponent>(e);
            if (tag && !tag->active) return;

            f32 hitT = 1e9f;
            bool hit = false;
            Vec3 hitNormal{ 0, 1, 0 };

            // Transform ray into entity local space for exact OBB / local AABB intersection!
            const Mat4 invWorld = tr.worldMatrix.inverse();
            const Vec3 localOrigin = invWorld.transformPoint(ray.origin);
            const Vec3 localDirUnnorm = invWorld.transformVector(ray.direction);
            const f32 dirScale = localDirUnnorm.length();
            if (dirScale < 1e-7f) return;
            const Ray localRay{ localOrigin, localDirUnnorm / dirScale };

            if (const auto* mr = reg.tryGet<ecs::MeshRendererComponent>(e))
            {
                if (!mr->visible) return;
                if (const Mesh* mesh = assets.getMesh(mr->mesh); mesh && mesh->bounds().isValid())
                {
                    const auto* col = reg.tryGet<ecs::ColliderComponent>(e);
                    const bool exactTriMesh = (col && col->shape == ecs::ColliderShape::TriangleMesh);
                    f32 localT = 0.0f;
                    if (exactTriMesh)
                    {
                        Vec3 localN{ 0, 1, 0 };
                        if (mesh->raycastTrianglesLocal(localRay, closest.distance * dirScale, localT, localN))
                        {
                            hit       = true;
                            hitT      = localT / dirScale;
                            hitNormal = tr.worldRotation.rotate(localN).normalized();
                        }
                    }
                    else if (localRay.intersectAABB(mesh->bounds(), localT))
                    {
                        hit = true;
                        hitT = localT / dirScale;
                    }
                }
            }
            else if (const auto* col = reg.tryGet<ecs::ColliderComponent>(e))
            {
                f32 localT = 0.0f;
                if (col->shape == ecs::ColliderShape::Sphere)
                {
                    if (localRay.intersectSphere(col->offset, col->radius, localT))
                    {
                        hit = true;
                        hitT = localT / dirScale;
                    }
                }
                else
                {
                    const AABB box{ col->offset - col->halfExtents, col->offset + col->halfExtents };
                    if (localRay.intersectAABB(box, localT))
                    {
                        hit = true;
                        hitT = localT / dirScale;
                    }
                }
            }
            else if (reg.has<ecs::LightComponent>(e))
            {
                f32 worldT = 0.0f;
                if (ray.intersectSphere(tr.worldPosition, 0.35f, worldT))
                {
                    hit = true;
                    hitT = worldT;
                }
            }

            if (hit && hitT > 0.02f && hitT < closest.distance)
            {
                closest.hit      = true;
                closest.entity   = e;
                closest.distance = hitT;
                closest.point    = ray.at(hitT);
                closest.normal   = hitNormal;
            }
        });

        return closest;
    }

    RaycastHit PhysicsWorld::sphereCast(
        const Scene& scene,
        const AssetManager& assets,
        const Vec3& origin,
        const Vec3& direction,
        f32 radius,
        f32 maxDistance,
        ecs::EntityId ignoreEntity)
    {
        RaycastHit closest;
        closest.distance = (std::max)(0.05f, maxDistance);

        const f32 dLen = direction.length();
        if (dLen < 1e-6f) return closest;
        const Vec3 dir = direction / dLen;
        const f32 r = (std::max)(0.01f, radius);
        const auto& reg = scene.registry();

        // Minkowski-expanded ray vs local AABB / collider test (exact conservative sphere sweep)
        reg.each<ecs::TransformComponent>([&](ecs::EntityId e, const ecs::TransformComponent& tr) {
            if (e == ignoreEntity) return;
            const auto* tag = reg.tryGet<ecs::TagComponent>(e);
            if (tag && !tag->active) return;
            // Skip landscape & trigger-only colliders for character/camera sphere casts
            if (tag && tag->tag == "Landscape") return;
            if (const auto* col = reg.tryGet<ecs::ColliderComponent>(e); col && col->isTrigger) return;

            const Mat4 invWorld = tr.worldMatrix.inverse();
            const Vec3 localOrigin = invWorld.transformPoint(origin);
            const Vec3 localDirUnnorm = invWorld.transformVector(dir);
            const f32 dirScale = localDirUnnorm.length();
            if (dirScale < 1e-7f) return;
            const Ray localRay{ localOrigin, localDirUnnorm / dirScale };
            const Vec3 localExpand{
                r / (std::max)(0.01f, std::abs(tr.worldScale.x)),
                r / (std::max)(0.01f, std::abs(tr.worldScale.y)),
                r / (std::max)(0.01f, std::abs(tr.worldScale.z))
            };

            f32 hitT = 1e9f;
            bool hit = false;
            if (const auto* col = reg.tryGet<ecs::ColliderComponent>(e))
            {
                f32 localT = 0.0f;
                if (col->shape == ecs::ColliderShape::Sphere)
                {
                    const f32 expR = col->radius + (std::max)({ localExpand.x, localExpand.y, localExpand.z });
                    if (localRay.intersectSphere(col->offset, expR, localT))
                    {
                        hit = true;
                        hitT = localT / dirScale;
                    }
                }
                else
                {
                    const AABB box{ col->offset - col->halfExtents - localExpand, col->offset + col->halfExtents + localExpand };
                    if (localRay.intersectAABB(box, localT))
                    {
                        hit = true;
                        hitT = localT / dirScale;
                    }
                }
            }
            else if (const auto* mr = reg.tryGet<ecs::MeshRendererComponent>(e))
            {
                if (!mr->visible) return;
                if (const Mesh* mesh = assets.getMesh(mr->mesh); mesh && mesh->bounds().isValid())
                {
                    const AABB expBox{ mesh->bounds().min - localExpand, mesh->bounds().max + localExpand };
                    f32 localT = 0.0f;
                    if (localRay.intersectAABB(expBox, localT))
                    {
                        hit = true;
                        hitT = localT / dirScale;
                    }
                }
            }

            if (hit && hitT >= 0.0f && hitT < closest.distance)
            {
                closest.hit      = true;
                closest.entity   = e;
                closest.distance = hitT;
                closest.point    = origin + dir * hitT;
                const Vec3 toHit = closest.point - tr.worldPosition;
                closest.normal   = (toHit.lengthSq() > 1e-6f) ? toHit.normalized() : -dir;
            }
        });

        // Also check sculpted terrain height along sweep steps
        const u32 steps = 12;
        for (u32 i = 1; i <= steps; ++i)
        {
            const f32 t = closest.distance * (static_cast<f32>(i) / static_cast<f32>(steps));
            const Vec3 p = origin + dir * t;
            const f32 gy = scene.sampleGroundHeight(p.x, p.z);
            if (p.y - r <= gy)
            {
                closest.hit      = true;
                closest.entity   = ecs::kNullEntity;
                closest.distance = t;
                closest.point    = { p.x, gy, p.z };
                closest.normal   = Vec3::unitY();
                break;
            }
        }

        return closest;
    }

    std::vector<ecs::EntityId> PhysicsWorld::overlapSphere(
        const Scene& scene,
        const Vec3& center,
        f32 radius,
        ecs::EntityId ignoreEntity)
    {
        std::vector<ecs::EntityId> results;
        const f32 r = (std::max)(0.01f, radius);
        const auto& reg = scene.registry();

        reg.each<ecs::TransformComponent>([&](ecs::EntityId e, const ecs::TransformComponent& tr) {
            if (e == ignoreEntity) return;
            const auto* tag = reg.tryGet<ecs::TagComponent>(e);
            if (tag && !tag->active) return;

            f32 entRadius = 0.5f;
            Vec3 entCenter = tr.worldPosition;
            if (const auto* col = reg.tryGet<ecs::ColliderComponent>(e))
            {
                entCenter = tr.worldPosition + tr.worldRotation.rotate(col->offset * tr.worldScale);
                if (col->shape == ecs::ColliderShape::Sphere)
                    entRadius = scaledRadius(tr, *col);
                else
                    entRadius = (col->halfExtents * tr.worldScale).length();
            }
            const f32 sumR = r + entRadius;
            if ((entCenter - center).lengthSq() <= sumR * sumR)
            {
                results.push_back(e);
            }
        });
        return results;
    }

    PartRaycastHit PhysicsWorld::raycastEntityParts(
        const Scene& scene,
        const Ray& ray,
        f32 maxDistance,
        ecs::EntityId ignoreEntity)
    {
        PartRaycastHit closest{};
        closest.distance = (std::max)(0.05f, maxDistance);
        const auto& reg = scene.registry();

        reg.each<ecs::TransformComponent, ecs::EntityPartComponent>(
            [&](ecs::EntityId e, const ecs::TransformComponent& tr, const ecs::EntityPartComponent& epc) {
                if (e == ignoreEntity) return;
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if (tag && !tag->active) return;

                const auto* anim = reg.tryGet<ecs::AnimatorComponent>(e);
                const Mat4 invWorld = tr.worldMatrix.inverse();
                const Vec3 localOrigin = invWorld.transformPoint(ray.origin);
                const Vec3 localDirUnnorm = invWorld.transformVector(ray.direction);
                const f32 dirScale = localDirUnnorm.length();
                if (dirScale < 1e-7f) return;
                const Ray localRay{ localOrigin, localDirUnnorm / dirScale };

                for (usize i = 0; i < epc.parts.size(); ++i)
                {
                    const auto& part = epc.parts[i];
                    if (part.detached) continue;

                    Vec3 centerModel = part.localOffset;
                    if (anim && anim->hasValidPose && !anim->boneModelPositions.empty() && !part.attachBoneName.empty())
                    {
                        // Optional bone-indexed lookup encoded via numeric string or matched index
                        const usize boneCount = anim->boneModelPositions.size();
                        bool matched = false;
                        if (part.attachBoneName == "Head" && boneCount > 2) { centerModel += anim->boneModelPositions[2]; matched = true; }
                        else if (part.attachBoneName == "Chest" && boneCount > 1) { centerModel += anim->boneModelPositions[1]; matched = true; }
                        if (!matched) centerModel += anim->boneModelPositions[0];
                    }

                    const AABB box{ centerModel - part.halfExtents, centerModel + part.halfExtents };
                    f32 localT = 0.0f;
                    if (localRay.intersectAABB(box, localT))
                    {
                        const f32 worldT = localT / dirScale;
                        if (worldT > 0.02f && worldT < closest.distance)
                        {
                            closest.hit              = true;
                            closest.entity           = e;
                            closest.partIndex        = i;
                            closest.partName         = part.name;
                            closest.distance         = worldT;
                            closest.damageMultiplier = part.damageMultiplier;
                            closest.isWeakPoint      = part.isWeakPoint;
                            closest.point            = ray.at(worldT);
                            const Vec3 hitModel      = localRay.at(localT) - centerModel;
                            const Vec3 rel{
                                hitModel.x / (std::max)(0.01f, part.halfExtents.x),
                                hitModel.y / (std::max)(0.01f, part.halfExtents.y),
                                hitModel.z / (std::max)(0.01f, part.halfExtents.z)
                            };
                            Vec3 nLocal{ 0.0f, 1.0f, 0.0f };
                            if (std::abs(rel.x) >= std::abs(rel.y) && std::abs(rel.x) >= std::abs(rel.z))
                                nLocal = { rel.x >= 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f };
                            else if (std::abs(rel.z) >= std::abs(rel.y))
                                nLocal = { 0.0f, 0.0f, rel.z >= 0.0f ? 1.0f : -1.0f };
                            else
                                nLocal = { 0.0f, rel.y >= 0.0f ? 1.0f : -1.0f, 0.0f };
                            closest.normal = tr.worldRotation.rotate(nLocal).normalized();
                        }
                    }
                }
            });

        return closest;
    }
}
