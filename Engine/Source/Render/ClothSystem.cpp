// T13.5 / T23.2 cloth: see ClothSystem.h.
#include "ClothSystem.h"
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Content/Garment.h>
#include <Acheron/Content/Rig.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Hero.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <tuple>

namespace acheron::render::detail
{
    using namespace gfx;

    namespace
    {
        constexpr u32 kStateStride      = 48;
        constexpr u32 kInnerPointStride = 32;

        u64 hashOf(const std::string& s)
        {
            u64 h = 1469598103934665603ull;
            for (const char c : s) h = (h ^ static_cast<u8>(c)) * 1099511628211ull;
            return h;
        }

        f32 complianceOf(f32 stiffness, f32 softest)
        {
            return stiffness >= 1.0f ? 0.0f : softest * std::pow(10.0f, -6.0f * std::clamp(stiffness, 0.0f, 1.0f));
        }

        bool segmentHitsTriangle(const Vec3& p0, const Vec3& p1, const Vec3& a, const Vec3& b, const Vec3& c)
        {
            const Vec3 dir = p1 - p0;
            const Vec3 e1 = b - a, e2 = c - a;
            const Vec3 h = Vec3::cross(dir, e2);
            const f32 det = Vec3::dot(e1, h);
            if (std::abs(det) < 1e-8f) return false;
            const f32 inv = 1.0f / det;
            const Vec3 s = p0 - a;
            const f32 u = inv * Vec3::dot(s, h);
            if (u < 0.0f || u > 1.0f) return false;
            const Vec3 q = Vec3::cross(s, e1);
            const f32 v = inv * Vec3::dot(dir, q);
            if (v < 0.0f || u + v > 1.0f) return false;
            const f32 t = inv * Vec3::dot(e2, q);
            return t >= 0.0f && t <= 1.0f;
        }

        // Capsules whose bone axis physically pierces straight through the closed rest-pose garment
        // (and their descendant appendage bones, e.g. a monkey tail exiting through a closed-back coat)
        // would otherwise skewer and snag the cloth. Trunk/leg/arm bones stay strictly inside and keep colliding.
        u64 restPiercingCapsuleMask(std::span<const content::Vertex> verts, std::span<const u32> indices,
                                    std::span<const world::BodyCapsule> restCaps, const content::SkeletonAsset* skel)
        {
            if (verts.empty() || indices.size() < 3 || restCaps.empty()) return 0ull;
            AABB clothBox{};
            for (const content::Vertex& v : verts) clothBox.expand(v.position);
            u64 mask = 0ull;
            std::vector<bool> piercedBone(skel ? skel->bones.size() : 0, false);
            const usize capN = (std::min<usize>)(restCaps.size(), 64);
            for (usize ci = 0; ci < capN; ++ci)
            {
                const Vec3& a = restCaps[ci].a;
                const Vec3& b = restCaps[ci].b;
                if ((a - b).lengthSq() < 1e-6f) continue;
                AABB segBox{};
                segBox.expand(a);
                segBox.expand(b);
                if (segBox.max.x < clothBox.min.x || segBox.min.x > clothBox.max.x ||
                    segBox.max.y < clothBox.min.y || segBox.min.y > clothBox.max.y ||
                    segBox.max.z < clothBox.min.z || segBox.min.z > clothBox.max.z) continue;
                for (usize t = 0; t + 2 < indices.size(); t += 3)
                {
                    if (segmentHitsTriangle(a, b, verts[indices[t]].position, verts[indices[t + 1]].position, verts[indices[t + 2]].position))
                    {
                        mask |= 1ull << ci;
                        if (restCaps[ci].joint < piercedBone.size()) piercedBone[restCaps[ci].joint] = true;
                        break;
                    }
                }
            }
            if (skel && !piercedBone.empty())
            {
                for (usize bi = 0; bi < skel->bones.size(); ++bi)
                {
                    for (i32 p = skel->bones[bi].parentIndex; p >= 0 && static_cast<usize>(p) < piercedBone.size(); p = skel->bones[static_cast<usize>(p)].parentIndex)
                        if (piercedBone[static_cast<usize>(p)]) { piercedBone[bi] = true; break; }
                }
                for (usize ci = 0; ci < capN; ++ci)
                    if (restCaps[ci].joint < piercedBone.size() && piercedBone[restCaps[ci].joint]) mask |= 1ull << ci;
            }
            return mask;
        }
    }

    ClothSystem::ClothSystem(GfxDevice& device, content::AssetDatabase& assets) : m_device(device), m_assets(assets)
    {
        auto& pc      = device.pipelines();
        m_step        = pc.createCompute({ "World.ClothStep", { "World/Cloth.hlsl", "ClothStepCS", "cs_6_6" } });
        m_step1k      = pc.createCompute({ "World.ClothStep1k", { "World/Cloth.hlsl", "ClothStep1kCS", "cs_6_6" } });
        m_gatherLayer = pc.createCompute({ "World.ClothGatherLayer", { "World/Cloth.hlsl", "ClothGatherLayerCS", "cs_6_6" } });
        m_write       = pc.createCompute({ "World.ClothWrite", { "World/Cloth.hlsl", "ClothWriteCS", "cs_6_6" } });
    }

    ClothSystem::~ClothSystem()
    {
        for (auto& [id, c] : m_cages) destroy(c);
        for (auto& [id, s] : m_states) if (s.particles.isValid()) m_device.destroy(s.particles);
        if (m_innerPoints.isValid()) m_device.destroy(m_innerPoints);
        for (PipelineHandle p : { m_step, m_step1k, m_gatherLayer, m_write }) if (p.isValid()) m_device.pipelines().destroy(p);
    }

    void ClothSystem::destroy(Cage& c)
    {
        for (BufferHandle b : { c.particles, c.links, c.fan, c.map, c.proxyBinds }) if (b.isValid()) m_device.destroy(b);
        c = {};
    }

    bool ClothSystem::ready() const
    {
        for (PipelineHandle p : { m_step, m_step1k, m_gatherLayer, m_write })
            if (!p.isValid() || !m_device.pipelines().get(p)) return false;
        return true;
    }

    // =====================================================================================
    // Shared planners & helpers (used identically by evaluateLods / addPass AND self-tests)
    // =====================================================================================
    u32 ClothSystem::planInnerLayerRanges(std::span<const InnerLayerInput> inputs,
                                          std::vector<InnerLayerRange>& outRanges,
                                          std::unordered_map<u64, i32>& scratchMaxLayer,
                                          std::unordered_map<u64, u32>& scratchTotal,
                                          std::unordered_map<u64, u32>& scratchStart,
                                          std::unordered_map<u64, u32>& scratchCursor)
    {
        outRanges.assign(inputs.size(), InnerLayerRange{});
        scratchMaxLayer.clear();
        scratchTotal.clear();
        scratchStart.clear();
        scratchCursor.clear();
        if (inputs.empty()) return 0u;

        // Pass 1: highest layer per character.
        for (const InnerLayerInput& in : inputs)
        {
            const auto it = scratchMaxLayer.find(in.character);
            if (it == scratchMaxLayer.end() || in.layer > it->second) scratchMaxLayer[in.character] = in.layer;
        }
        // Pass 2: total inner points each character needs across all layers below its highest layer.
        for (const InnerLayerInput& in : inputs)
        {
            if (in.layer < scratchMaxLayer[in.character]) scratchTotal[in.character] += in.particles;
        }
        // Pass 3: reserve strictly disjoint contiguous ranges per character BEFORE assigning any offsets.
        u32 totalPoints = 0u;
        for (const InnerLayerInput& in : inputs)
        {
            const auto totIt = scratchTotal.find(in.character);
            if (totIt == scratchTotal.end() || totIt->second == 0u) continue;
            if (scratchStart.contains(in.character)) continue;
            scratchStart[in.character]  = totalPoints;
            scratchCursor[in.character] = totalPoints;
            totalPoints += totIt->second;
        }
        // Pass 4: process contiguous layer batches so garments on layer L read ONLY layers < L of their own character.
        for (usize bStart = 0; bStart < inputs.size();)
        {
            usize bEnd = bStart + 1;
            while (bEnd < inputs.size() && inputs[bEnd].layer == inputs[bStart].layer) ++bEnd;

            // Read range for every cloth in this layer batch (committed particles from strictly lower layers).
            for (usize i = bStart; i < bEnd; ++i)
            {
                const u64 ch = inputs[i].character;
                if (const auto stIt = scratchStart.find(ch); stIt != scratchStart.end())
                {
                    outRanges[i].innerStart = stIt->second;
                    outRanges[i].innerCount = scratchCursor[ch] - stIt->second;
                }
            }
            // Write (gather) offsets for every cloth in this layer batch that has a higher layer on the same character.
            for (usize i = bStart; i < bEnd; ++i)
            {
                const u64 ch = inputs[i].character;
                if (inputs[i].layer < scratchMaxLayer[ch])
                {
                    outRanges[i].gatherAfter  = true;
                    outRanges[i].gatherOffset = scratchCursor[ch];
                    scratchCursor[ch] += inputs[i].particles;
                }
            }
            bStart = bEnd;
        }
        return totalPoints;
    }

    void ClothSystem::stepLodState(LodState& ls, bool wantCloth, bool hasDyn, f32 stepDt, f32 trans, bool* outSuppressed) noexcept
    {
        if (!ls.initialized)
        {
            ls.wantCloth   = wantCloth;
            ls.blend       = wantCloth ? 1.0f : 0.0f;
            ls.warmup      = 0.0f;
            ls.initialized = true;
        }
        else if (wantCloth)
        {
            ls.wantCloth = true;
            ls.warmup    = 0.0f;
            ls.blend     = (std::min)(1.0f, ls.blend + (stepDt > 0.0f ? stepDt / trans : 1.0f));
        }
        else
        {
            ls.wantCloth = false;
            if (hasDyn && ls.blend >= 0.999f && ls.warmup < 0.20f)
            {
                // Let Dynamic Bones wake up and settle into the hanging pose before crossfading out GPU cloth.
                ls.warmup += stepDt;
            }
            else
            {
                ls.blend = (std::max)(0.0f, ls.blend - (stepDt > 0.0f ? stepDt / trans : 1.0f));
            }
        }
        if (outSuppressed)
            *outSuppressed = hasDyn && ls.wantCloth && ls.blend >= 0.999f;
    }

    f32 ClothSystem::smoothBlend(f32 b) noexcept
    {
        b = std::clamp(b, 0.0f, 1.0f);
        return b * b * (3.0f - 2.0f * b);  // C1 smoothstep for zero-kink LOD handoff
    }

    void ClothSystem::fillClothJob(GpuClothJob& j, const world::ClothComponent& cloth, const CageBindings& cage,
                                   const Mat4& world, const Vec3& shift, f32 dt, const Vec3& wind, f32 time,
                                   u32 firstVertex, u32 stateUav, u32 capsuleSrv, u32 capsuleCount,
                                   bool fresh, f32 clothBlend, u32 innerUav, u32 innerStart, u32 innerCount, u32 flags)
    {
        const auto& M = world.m;
        const f32 scale = Vec3(M._11, M._12, M._13).length();
        j = {};
        j.world         = world;
        j.inverse       = world.inverse();
        j.shift         = shift;
        j.dt            = std::clamp(dt, 1e-4f, 1.0f / 20.0f);
        j.wind          = wind * cloth.windStrength;
        j.catches       = cloth.windStrength;  // T26.3
        j.time          = time;
        j.gravity       = Vec3{ 0.0f, -9.81f * cloth.gravity, 0.0f };
        j.scale         = scale;
        j.particles     = cage.particleCount;
        j.vertices      = cage.vertexCount;
        j.colors        = cage.colorStart.empty() ? 0u : static_cast<u32>(cage.colorStart.size() - 1);
        j.steps         = std::clamp(static_cast<u32>(std::ceil(j.dt * 60.0f * static_cast<f32>(std::clamp(cloth.steps, 2, 32)))), 1u, 64u);
        j.particleSrv   = cage.particleSrv;
        j.linkSrv       = cage.linkSrv;
        j.fanSrv        = cage.fanSrv;
        j.mapSrv        = cage.mapSrv;
        j.stateUav      = stateUav;
        j.firstVertex   = firstVertex;
        j.capsuleSrv    = capsuleSrv;
        j.capsuleCount  = capsuleCount;
        j.stretch       = complianceOf(cloth.stretchStiffness, 1e-2f);
        j.bend          = complianceOf(cloth.bendStiffness, 1.0f);
        j.damping       = std::clamp(cloth.damping, 0.0f, 20.0f);
        j.drag          = std::clamp(cloth.airDrag, 0.0f, 20.0f);
        j.halfThickness = cage.twoSided ? 0.0005f * std::clamp(cloth.thickness, 0.0f, 50.0f) : 0.0f;
        j.margin        = std::clamp(cloth.margin, 0.0f, 0.5f);
        j.maxDistance   = (std::max)(cloth.maxDistance, 0.0f);
        j.backstop      = cloth.backstop < 0.0f ? 1e6f : cloth.backstop;
        j.friction      = std::clamp(cloth.friction, 0.0f, 1.0f);
        j.fresh         = fresh ? 1u : 0u;
        j.clothBlend    = std::clamp(clothBlend, 0.0f, 1.0f);
        j.layerGap      = std::clamp(cloth.layerGap, 0.001f, 0.1f);
        j.proxyBindSrv  = cage.proxyBindSrv;
        j.innerUav      = innerCount > 0 ? innerUav : kInvalidIndex;
        j.innerCount    = innerCount;
        j.innerStart    = innerStart;
        j.flags         = flags;
        if (!cage.colorStart.empty())
            for (u32 i = 0; i < 36; ++i)
                j.colorStart[i] = cage.colorStart[(std::min)(static_cast<usize>(i), cage.colorStart.size() - 1)];
    }

    void ClothSystem::gatherBodyCapsules(const content::MeshAsset& clothMesh, const Mat4& clothWorld, u64 clothEntity,
                                         f32 clothReach, std::unordered_map<u64, u64>& pierceCache,
                                         std::span<const Body> bodies, std::vector<world::BodyCapsule>& outNow) const
    {
        outNow.clear();
        const auto& M = clothWorld.m;
        const f32 scale = Vec3(M._11, M._12, M._13).length();
        const Vec3 clothCenter = clothWorld.transformPoint(clothMesh.sphere.xyz());
        const f32 clothBoundR  = (clothMesh.sphere.w + clothReach) * scale + 0.35f;
        for (const Body& b : bodies)
        {
            if (b.entity == clothEntity || !b.skin || !b.mesh || b.skin->skinMatrices.empty()) continue;
            if ((b.world.transformPoint(b.mesh->sphere.xyz()) - clothCenter).length() >
                b.mesh->sphere.w * scale + clothBoundR) continue;

            const std::vector<world::BodyCapsule>& rest = content::bodiesOf(m_assets, *b.mesh, b.skin->skeleton.id, 0.80f);
            const f32 bodyScale = Vec3(b.world.m._11, b.world.m._12, b.world.m._13).length();
            u64 pierceMask = 0ull;
            if ((b.world.getTranslation() - clothWorld.getTranslation()).lengthSq() < 0.04f && !clothMesh.cpuVertices.empty())
            {
                const content::RigAsset* rig = m_assets.rig(b.skin->skeleton.id);
                const u64 rigRev = rig ? rig->revision : 0ull;
                const u64 pk = (b.mesh->id * 1099511628211ull) ^
                               (b.mesh->revision * 0x9E3779B97F4A7C15ull) ^
                               (rigRev * 0xBF58476D1CE4E5B9ull) ^
                               (static_cast<u64>(rest.size()) << 48);
                auto [itP, addedP] = pierceCache.try_emplace(pk, 0ull);
                if (addedP)
                {
                    const usize used = clothMesh.lods.empty() ? clothMesh.cpuIndices.size()
                                                              : (std::min)(clothMesh.cpuIndices.size(), static_cast<usize>(clothMesh.lods[0].indexCount));
                    itP->second = restPiercingCapsuleMask(clothMesh.cpuVertices, std::span(clothMesh.cpuIndices).first(used), rest, m_assets.skeleton(b.skin->skeleton.id));
                }
                pierceMask = itP->second;
            }
            for (usize ci = 0; ci < rest.size(); ++ci)
            {
                if (ci < 64 && (pierceMask & (1ull << ci)) != 0ull) continue;
                const world::BodyCapsule& r = rest[ci];
                const f32 capR = r.radius * bodyScale;
                if (r.joint >= b.skin->skinMatrices.size() || outNow.size() >= 64 || capR < 0.016f) continue;
                const Mat4& J = b.skin->skinMatrices[r.joint];
                outNow.push_back({ r.joint, b.world.transformPoint(J.transformPoint(r.a)), b.world.transformPoint(J.transformPoint(r.b)), capR });
            }
        }
    }

    void ClothSystem::evaluateLods(world::Scene& scene, const DVec3& cameraPos, f32 dt, u32 maxActiveCloths, bool clothOn)
    {
        ++m_lodFrame;
        auto& reg = scene.registry();
        if (!clothOn)
        {
            reg.each<world::DynamicBonesComponent>([](ecs::EntityId, world::DynamicBonesComponent& db) { db.suppressedByCloth = false; });
            m_lods.clear();
            return;
        }

        m_lodCandidates.clear();
        reg.each<world::ClothComponent, world::MeshRendererComponent, world::TransformComponent>(
            [&](ecs::EntityId e, const world::ClothComponent& c, const world::MeshRendererComponent& mr, const world::TransformComponent& tr) {
                if (!c.enabled || !mr.visible || (c.painting && !c.livePreview)) return;
                const f32 dist = static_cast<f32>((tr.worldPosition - cameraPos).length());
                m_lodCandidates.push_back({ e, e.pack(), dist, &c, reg.tryGet<world::DynamicBonesComponent>(e) });
            });

        // Nearest cloths get budget priority; ties break deterministically by layer then entity id.
        std::sort(m_lodCandidates.begin(), m_lodCandidates.end(), [](const LodCandidate& a, const LodCandidate& b) {
            if (std::abs(a.dist - b.dist) > 0.25f) return a.dist < b.dist;
            if (a.cloth->layer != b.cloth->layer) return a.cloth->layer < b.cloth->layer;
            return a.key < b.key;
        });

        const u32 budget = std::clamp(maxActiveCloths, 1u, kMaxCloths);
        u32 activeBudget = 0;
        u32 fallbacks = 0;
        const f32 stepDt = std::clamp(dt, 0.0f, 0.05f);

        for (const LodCandidate& cand : m_lodCandidates)
        {
            LodState& ls = m_lods[cand.key];
            ls.lastFrame = m_lodFrame;
            const f32 lodD = cand.cloth->lodDistance;
            const bool withinDist = lodD <= 0.0f || (ls.initialized
                ? (ls.wantCloth ? cand.dist <= lodD : cand.dist <= lodD * 0.92f)
                : cand.dist <= lodD);
            const bool want = withinDist && activeBudget < budget;
            if (want) ++activeBudget;

            const bool hasDyn = cand.db != nullptr && cand.db->enabled && cand.cloth->fallbackMode == 0 && !cand.db->groups.empty();
            const f32 trans = std::clamp(cand.cloth->lodTransition, 0.05f, 3.0f);
            bool suppressed = false;
            stepLodState(ls, want, hasDyn, stepDt, trans, cand.db ? &suppressed : nullptr);
            if (cand.db) cand.db->suppressedByCloth = suppressed;
            if (!want && ls.blend <= 1e-4f && hasDyn) ++fallbacks;
        }

        // Release stale entries and un-suppress any entity whose ClothComponent was removed or disabled.
        reg.each<world::DynamicBonesComponent>([&](ecs::EntityId e, world::DynamicBonesComponent& db) {
            if (!db.suppressedByCloth) return;
            const auto it = m_lods.find(e.pack());
            if (it == m_lods.end() || it->second.lastFrame != m_lodFrame) db.suppressedByCloth = false;
        });
        for (auto it = m_lods.begin(); it != m_lods.end();)
        {
            if (it->second.lastFrame + 240 < m_lodFrame) it = m_lods.erase(it);
            else ++it;
        }
        m_stats.fallbackToBones = fallbacks;
    }

    f32 ClothSystem::blendFor(u64 entityKey) const noexcept
    {
        const auto it = m_lods.find(entityKey);
        if (it == m_lods.end()) return 1.0f;
        return smoothBlend(it->second.blend);
    }

    u64 ClothSystem::computeCageKey(const world::ClothComponent& cloth, const content::MeshAsset& mesh)
    {
        const char* pPtr = cloth.paint.empty() ? nullptr : cloth.paint.data();
        const char* sPtr = cloth.stiffnessPaint.empty() ? nullptr : cloth.stiffnessPaint.data();
        const char* dPtr = cloth.distancePaint.empty() ? nullptr : cloth.distancePaint.data();
        if (cloth.cachedValid &&
            cloth.cachedMeshId == mesh.id &&
            cloth.cachedMeshRev == mesh.revision &&
            cloth.cachedPaintRev == cloth.paintRevision &&
            cloth.cachedPaintPtr == pPtr && cloth.cachedPaintSize == cloth.paint.size() &&
            cloth.cachedStiffPtr == sPtr && cloth.cachedStiffSize == cloth.stiffnessPaint.size() &&
            cloth.cachedDistPtr == dPtr && cloth.cachedDistSize == cloth.distancePaint.size() &&
            cloth.cachedPinned == cloth.pinned &&
            cloth.cachedUseProxy == cloth.useProxy &&
            cloth.cachedProxyMax == cloth.proxyMaxParticles)
        {
            return cloth.cachedCageKey;
        }

        ++m_paintHashes;
        u64 key = (mesh.id * 1099511628211ull) ^ (mesh.revision * 0x9E3779B97F4A7C15ull) ^
                  (cloth.paint.empty() ? static_cast<u64>(std::bit_cast<u32>(cloth.pinned)) : hashOf(cloth.paint));
        if (!cloth.stiffnessPaint.empty()) key ^= hashOf(cloth.stiffnessPaint) * 0xBF58476D1CE4E5B9ull;
        if (!cloth.distancePaint.empty())  key ^= hashOf(cloth.distancePaint)  * 0x94D049BB133111EBull;
        key ^= (cloth.useProxy ? 0x517CC1B727220A95ull : 0ull) ^ (static_cast<u64>(cloth.proxyMaxParticles) << 40);

        cloth.cachedCageKey   = key;
        cloth.cachedMeshId    = mesh.id;
        cloth.cachedMeshRev   = mesh.revision;
        cloth.cachedPaintRev  = cloth.paintRevision;
        cloth.cachedPaintPtr  = pPtr;
        cloth.cachedStiffPtr  = sPtr;
        cloth.cachedDistPtr   = dPtr;
        cloth.cachedPaintSize = cloth.paint.size();
        cloth.cachedStiffSize = cloth.stiffnessPaint.size();
        cloth.cachedDistSize  = cloth.distancePaint.size();
        cloth.cachedPinned    = cloth.pinned;
        cloth.cachedUseProxy  = cloth.useProxy;
        cloth.cachedProxyMax  = cloth.proxyMaxParticles;
        cloth.cachedValid     = true;
        return key;
    }

    ClothSystem::Cage& ClothSystem::cage(const world::ClothComponent& cloth, const content::MeshAsset& mesh, u64& key)
    {
        key = computeCageKey(cloth, mesh);
        const auto [it, added] = m_cages.try_emplace(key);
        Cage& c = it->second;
        c.used = static_cast<u32>(m_frame);
        if (!added) return c;

        std::vector<f32> freedom = cloth.paint.empty() ? std::vector<f32>{} : world::unpackClothPaint(cloth.paint, mesh.cpuVertices.size());
        if (freedom.empty()) freedom = world::clothDefaultFreedom(mesh.cpuVertices, cloth.pinned);
        std::vector<f32> stiffness = cloth.stiffnessPaint.empty() ? std::vector<f32>{} : world::unpackClothPaint(cloth.stiffnessPaint, mesh.cpuVertices.size());
        std::vector<f32> bodyDist  = cloth.distancePaint.empty()  ? std::vector<f32>{} : content::unpackBodyDistancePaint(cloth.distancePaint, mesh.cpuVertices.size());

        world::ClothBuildOptions opt{};
        opt.stiffness    = stiffness;
        opt.bodyDistance = bodyDist;
        opt.allowProxy   = cloth.useProxy;
        opt.maxParticles = static_cast<u32>(std::clamp(cloth.proxyMaxParticles, 128, static_cast<i32>(world::kClothMaxParticles)));

        const usize used = mesh.lods.empty() ? mesh.cpuIndices.size() : (std::min)(mesh.cpuIndices.size(), static_cast<usize>(mesh.lods[0].indexCount));
        const world::ClothCage made = world::makeCloth(mesh.cpuVertices, std::span(mesh.cpuIndices).first(used), freedom, opt);
        if (!made.problem.empty())
        {
            ACH_LOG_WARN("Cloth", "'{}' stays stiff: {}.", mesh.name, made.problem);
            return c;
        }
        const auto buffer = [&](const char* name, const void* data, usize bytes, u32 stride) {
            BufferDesc d{};
            d.size   = bytes;
            d.stride = stride;
            d.usage  = BufferUsage::ShaderResource;
            d.name   = name;
            return m_device.createBuffer(d, data);
        };
        c.particles     = buffer("Cloth.Particles", made.particles.data(), made.particles.size() * sizeof(world::ClothParticle), sizeof(world::ClothParticle));
        c.links         = buffer("Cloth.Links", made.links.data(), made.links.size() * sizeof(world::ClothLink), sizeof(world::ClothLink));
        c.fan           = buffer("Cloth.Fan", made.fan.data(), made.fan.size() * 4, 4);
        c.map           = buffer("Cloth.Map", made.particleOf.data(), made.particleOf.size() * 4, 4);
        if (!made.proxyBinds.empty())
            c.proxyBinds = buffer("Cloth.ProxyBinds", made.proxyBinds.data(), made.proxyBinds.size() * sizeof(world::ClothProxyBind), sizeof(world::ClothProxyBind));
        c.particleCount = static_cast<u32>(made.particles.size());
        c.vertexCount   = static_cast<u32>(made.particleOf.size());
        c.colorStart    = made.colorStart;
        c.reach         = made.reach;
        c.twoSided      = made.twoSided;
        c.isProxy       = made.isProxy;
        ACH_LOG_INFO("Cloth", "'{}': {} particles ({}{}), {} links in {} colours, longest tether {:.2f} m.",
            mesh.name, c.particleCount, made.isProxy ? "proxy for " : "", made.isProxy ? std::to_string(c.vertexCount) + " verts" : (made.thickShell ? "thick shell" : "direct"),
            made.links.size(), made.colorStart.size() - 1, made.reach);
        return c;
    }

    f32 ClothSystem::reach(const world::ClothComponent& cloth, const content::MeshAsset& mesh)
    {
        if (mesh.cpuVertices.empty()) return 0.0f;
        u64 key = 0;
        const Cage& c = cage(cloth, mesh, key);
        return c.particleCount > 0 ? (std::max)(c.reach, 0.05f) : 0.0f;
    }

    void ClothSystem::addPass(RenderGraph& graph, const WorldViewCB& cb, RGBuffer vertices, f32 time, f32 dt, const DVec3& renderOrigin, bool cut, const Vec2& windDir, f32 windSpeed)
    {
        ++m_frame;
        const u32 savedFallbacks = m_stats.fallbackToBones;
        m_stats = {};
        m_stats.fallbackToBones = savedFallbacks;
        for (auto it = m_states.begin(); it != m_states.end();)
        {
            if (it->second.frame + 240 < m_frame)
            {
                m_device.destroy(it->second.particles);
                it = m_states.erase(it);
            }
            else ++it;
        }
        for (auto it = m_cages.begin(); it != m_cages.end();)
        {
            if (it->second.used + 240 < m_frame) { destroy(it->second); it = m_cages.erase(it); }
            else ++it;
        }

        // T23.2: sort by ascending layer so inner cloths simulate and gather before outer layers.
        std::stable_sort(m_sources.begin(), m_sources.end(), [](const Source& a, const Source& b) {
            if (a.cloth->layer != b.cloth->layer) return a.cloth->layer < b.cloth->layer;
            return a.character < b.character;
        });

        // Pre-resolve active cages and plan strictly disjoint per-character inner-layer ranges BEFORE building jobs.
        m_activeIndices.clear();
        m_resolvedKeys.clear();
        m_resolvedCages.clear();
        m_layerInputs.clear();
        for (u32 si = 0; si < m_sources.size() && m_activeIndices.size() < kMaxCloths; ++si)
        {
            const Source& s = m_sources[si];
            u64 key = 0;
            Cage& c = cage(*s.cloth, *s.mesh, key);
            if (c.particleCount == 0) continue;
            m_activeIndices.push_back(si);
            m_resolvedKeys.push_back(key);
            m_resolvedCages.push_back(&c);
            m_layerInputs.push_back({ s.character, s.cloth->layer, c.particleCount });
        }

        const u32 totalInnerPoints = planInnerLayerRanges(
            m_layerInputs, m_layerRanges, m_scratchMaxLayer, m_scratchTotal, m_scratchStart, m_scratchCursor);

        m_jobs.clear();
        m_items.clear();
        const Vec3 baseWind{ windDir.x * windSpeed, 0.0f, windDir.y * windSpeed };

        for (usize ai = 0; ai < m_activeIndices.size(); ++ai)
        {
            const Source& s = m_sources[m_activeIndices[ai]];
            const u64 key   = m_resolvedKeys[ai];
            Cage& c         = *m_resolvedCages[ai];
            const InnerLayerRange& lr = m_layerRanges[ai];

            State& st = m_states[s.entity];
            const bool fresh = !st.particles.isValid() || st.cage != key || st.frame + 1 != m_frame || cut;
            if (!st.particles.isValid() || st.cage != key)
            {
                if (st.particles.isValid()) m_device.destroy(st.particles);
                BufferDesc d{};
                d.size   = u64{ c.particleCount } * kStateStride;
                d.stride = kStateStride;
                d.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
                d.name   = "Cloth.State";
                st.particles = m_device.createBuffer(d);
                st.cage      = key;
            }

            const Vec3 shift = (st.origin - renderOrigin).toFloat();
            gatherBodyCapsules(*s.mesh, s.world, s.entity, c.reach, c.pierceCache, m_bodies, m_nowCaps);
            const bool known = !fresh && st.before.size() == m_nowCaps.size();
            m_gpuCaps.clear();
            for (usize i = 0; i < m_nowCaps.size(); ++i)
                m_gpuCaps.push_back({ m_nowCaps[i].a, m_nowCaps[i].radius, m_nowCaps[i].b, 0.0f,
                                      known ? st.before[i].a + shift : m_nowCaps[i].a, 0.0f,
                                      known ? st.before[i].b + shift : m_nowCaps[i].b, 0.0f });
            const u32 capsuleCount = static_cast<u32>(m_gpuCaps.size());
            if (m_gpuCaps.empty()) m_gpuCaps.push_back({});
            const u32 capsuleSrv = m_device.uploadFrameStructured(m_gpuCaps.data(), static_cast<u32>(m_gpuCaps.size()));

            CageBindings cbBind{};
            cbBind.particleCount = c.particleCount;
            cbBind.vertexCount   = c.vertexCount;
            cbBind.particleSrv   = m_device.get(c.particles).srv;
            cbBind.linkSrv       = m_device.get(c.links).srv;
            cbBind.fanSrv        = m_device.get(c.fan).srv;
            cbBind.mapSrv        = m_device.get(c.map).srv;
            cbBind.proxyBindSrv  = c.proxyBinds.isValid() ? m_device.get(c.proxyBinds).srv : kInvalidIndex;
            cbBind.twoSided      = c.twoSided;
            cbBind.colorStart    = c.colorStart;

            GpuClothJob j{};
            fillClothJob(j, *s.cloth, cbBind, s.world, shift, dt, baseWind, time,
                         s.firstVertex, kInvalidIndex, capsuleSrv, capsuleCount,
                         fresh, s.clothBlend, kInvalidIndex, lr.innerStart, lr.innerCount, 0u);
            m_jobs.push_back(j);
            m_items.push_back({ st.particles, c.particleCount, c.vertexCount, s.cloth->layer, s.character, lr.gatherOffset, lr.gatherAfter });
            st.frame  = m_frame;
            st.origin = renderOrigin;
            st.before.assign(m_nowCaps.begin(), m_nowCaps.end());
            m_stats.particles += c.particleCount;
            m_stats.links     += c.colorStart.back();
            m_stats.capsules  += capsuleCount;
            if (c.isProxy) ++m_stats.proxies;
        }
        m_sources.clear();
        m_bodies.clear();
        m_stats.cloths = static_cast<u32>(m_jobs.size());
        if (m_jobs.empty()) return;

        // Grow persistent inner-layer point buffer only when layered clothing is active.
        const bool hasLayers = totalInnerPoints > 0;
        if (hasLayers && totalInnerPoints > m_innerPointsCap)
        {
            if (m_innerPoints.isValid()) m_device.destroy(m_innerPoints);
            m_innerPointsCap = (std::max)(totalInnerPoints, 2048u);
            BufferDesc d{};
            d.size   = u64{ m_innerPointsCap } * kInnerPointStride;
            d.stride = kInnerPointStride;
            d.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            d.name   = "Cloth.InnerLayers";
            m_innerPoints = m_device.createBuffer(d);
        }

        // Build contiguous layer batches (usually 1 batch; 2-3 when shirt/coat/cape are layered).
        m_batches.clear();
        for (u32 i = 0; i < m_jobs.size();)
        {
            u32 j = i + 1;
            while (j < m_jobs.size() && m_items[j].layer == m_items[i].layer) ++j;
            m_batches.push_back({ i, j - i });
            i = j;
        }
        m_stats.layers = static_cast<u32>(m_batches.size());

        m_imported.clear();
        for (const Item& i : m_items) m_imported.push_back(graph.importBuffer(i.state));
        RGBuffer innerRg{};
        if (hasLayers) innerRg = graph.importBuffer(m_innerPoints);

        struct ClothData
        {
            RGBuffer verts, inner;
            std::array<RGBuffer, kMaxCloths> states{};
            u32 stateCount{ 0 };
        };
        graph.addPass<ClothData>("Cloth Simulation", RGQueue::Graphics,
            [&](RGBuilder& b, ClothData& d) {
                b.computePass();
                d.verts = b.write(vertices, RGAccess::UnorderedAccess);
                if (hasLayers) d.inner = b.write(innerRg, RGAccess::UnorderedAccess);
                d.stateCount = static_cast<u32>(m_imported.size());
                for (u32 i = 0; i < d.stateCount; ++i) d.states[i] = b.write(m_imported[i], RGAccess::UnorderedAccess);
            },
            [this, cb, hasLayers](const ClothData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const u32 innerUav = hasLayers ? ctx.uav(d.inner) : kInvalidIndex;
                for (usize i = 0; i < m_jobs.size(); ++i)
                {
                    m_jobs[i].stateUav = ctx.uav(d.states[i]);
                    if (m_jobs[i].innerCount > 0) m_jobs[i].innerUav = innerUav;
                }
                const u32 jobsSrv  = m_device.uploadFrameStructured(m_jobs.data(), static_cast<u32>(m_jobs.size()));
                const u32 vertsUav = ctx.uav(d.verts);
                const auto waitStates = [&] { for (u32 i = 0; i < d.stateCount; ++i) cmd.uavBarrier(ctx.buffer(d.states[i]).resource.Get()); };

                // Execute layer by layer: Step (with fused shared-memory normals) -> Gather inner layer (for outer layers)
                for (const LayerBatch& batch : m_batches)
                {
                    constexpr u32 kStep1kMaxParticles = 768u;
                    bool allFit1k = true;
                    for (u32 k = batch.first; k < batch.first + batch.count; ++k)
                        if (m_items[k].particles > kStep1kMaxParticles) { allFit1k = false; break; }
                    u32 stepArgs[3] = { jobsSrv, vertsUav, batch.first };
                    cmd.setPipeline(allFit1k ? m_step1k : m_step);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    cmd.setPushConstants(stepArgs, 3);
                    cmd.dispatch(batch.count);
                    waitStates();

                    if (hasLayers)
                    {
                        bool gathered = false;
                        cmd.setPipeline(m_gatherLayer);
                        if (!cmd.hasValidPipeline()) return;
                        for (u32 k = batch.first; k < batch.first + batch.count; ++k)
                        {
                            if (!m_items[k].gatherAfter) continue;
                            u32 gArgs[4] = { jobsSrv, innerUav, k, m_items[k].gatherOffset };
                            cmd.setPushConstants(gArgs, 4);
                            cmd.dispatch((m_items[k].particles + 63) / 64);
                            gathered = true;
                        }
                        if (gathered) cmd.uavBarrier(ctx.buffer(d.inner).resource.Get());
                    }
                }

                // Write all simulated cloths back into dynamic GeometryPool.Vertices
                cmd.setPipeline(m_write);
                if (!cmd.hasValidPipeline()) return;
                for (u32 k = 0; k < m_jobs.size(); ++k)
                {
                    u32 wArgs[3] = { jobsSrv, vertsUav, k };
                    cmd.setPushConstants(wArgs, 3);
                    cmd.dispatch((m_items[k].vertices + 63) / 64);
                }
                cmd.uavBarrier(ctx.buffer(d.verts).resource.Get());
            });
    }

    // =====================================================================================
    // T23.2 GPU Readback Self-Test & Ablations (called ONLY in --selftest, never in frames)
    // =====================================================================================
    std::string ClothSystem::runGpuSelfTest(std::string& report)
    {
        if (!ready()) return "cloth compute pipelines not ready";

        // Preserve live LOD & stats state around isolated self-test runs.
        const auto savedLods     = m_lods;
        const u64  savedLodFrame = m_lodFrame;
        const ClothStats savedStats = m_stats;
        struct StateGuard
        {
            ClothSystem* self;
            std::unordered_map<u64, LodState> lods;
            u64 lodFrame;
            ClothStats stats;
            ~StateGuard() { self->m_lods = std::move(lods); self->m_lodFrame = lodFrame; self->m_stats = stats; }
        } guard{ this, savedLods, savedLodFrame, savedStats };

        // =========================================================================
        // TEST 0A: Multi-character x multi-layer inner-buffer range planning (Item 1)
        // 2 characters (A, B) x 3 layers (L0, L1, L2) through planInnerLayerRanges (exact addPass planner).
        // =========================================================================
        {
            const std::array<InnerLayerInput, 6> in{{
                { 101ull, 0, 120u }, { 202ull, 0, 200u },
                { 101ull, 1, 150u }, { 202ull, 1, 250u },
                { 101ull, 2, 110u }, { 202ull, 2, 180u }
            }};
            std::vector<InnerLayerRange> ranges;
            std::unordered_map<u64, i32> sMax;
            std::unordered_map<u64, u32> sTot, sStart, sCur;
            const u32 total = planInnerLayerRanges(in, ranges, sMax, sTot, sStart, sCur);
            // Char 101 needs 120 + 150 = 270; Char 202 needs 200 + 250 = 450; Total = 720.
            if (total != 720u) return std::format("2char x 3layer total inner points {} != 720", total);
            // Verify strictly disjoint character ranges
            const u32 aStart = ranges[0].innerStart, aEnd = aStart + 270u;
            const u32 bStart = ranges[1].innerStart, bEnd = bStart + 450u;
            if (!(aEnd <= bStart || bEnd <= aStart))
                return std::format("2char x 3layer ranges overlap: A=[{},{}) B=[{},{})", aStart, aEnd, bStart, bEnd);
            // Verify every gather write stays inside its own character's range and never overlaps any other gather write
            std::vector<u64> owner(total, 0ull);
            for (usize i = 0; i < in.size(); ++i)
            {
                if (ranges[i].innerStart != (in[i].character == 101ull ? aStart : bStart))
                    return "character innerStart shifted across layers";
                if (ranges[i].gatherAfter)
                {
                    if (ranges[i].gatherOffset + in[i].particles > total) return "gatherOffset out of bounds";
                    for (u32 k = 0; k < in[i].particles; ++k)
                    {
                        u64& slot = owner[ranges[i].gatherOffset + k];
                        if (slot != 0ull) return std::format("inner layer buffer collision at index {} between char {} and {}", ranges[i].gatherOffset + k, slot, in[i].character);
                        slot = in[i].character;
                    }
                }
            }
            // Verify L0 reads 0, L1 reads own L0, L2 reads own L0+L1
            if (ranges[0].innerCount != 0u || ranges[1].innerCount != 0u ||
                ranges[2].innerCount != 120u || ranges[3].innerCount != 200u ||
                ranges[4].innerCount != 270u || ranges[5].innerCount != 450u ||
                ranges[4].gatherAfter || ranges[5].gatherAfter)
                return "2char x 3layer innerCount/gatherAfter mismatch";
        }

        // Helper: run N frames of real GPU ClothStep + ClothGatherLayer + ClothWrite
        // using the shared fillClothJob & planInnerLayerRanges functions.
        struct TestClothInput
        {
            const content::MeshData* mesh{ nullptr };
            world::ClothCage cage;
            world::ClothComponent comp;
            u64 character{ 1 };
            u32 flags{ 0 };
            bool forceStep2k{ false };
        };
        struct FrameInput
        {
            f32 dt{ 1.0f / 60.0f };
            f32 time{ 0.0f };
            Mat4 world{ Mat4::identity() };
            std::vector<Mat4> palette;                    // skin matrices for this frame
            std::vector<world::BodyCapsule> capsules;     // world-space capsules (gathered via shared gatherBodyCapsules)
            f32 clothBlend{ 1.0f };
            bool fresh{ false };
            Vec3 wind{ 0.0f, 0.0f, 0.0f };
        };

        auto cpuSkinMesh = [](const content::MeshData& m, std::span<const Mat4> pal) -> std::vector<content::Vertex> {
            std::vector<content::Vertex> out = m.vertices;
            if (pal.empty() || m.skinWeights.size() != m.vertices.size()) return out;
            for (usize i = 0; i < m.vertices.size(); ++i)
            {
                const content::SkinWeight& sw = m.skinWeights[i];
                Mat4 sm{};
                std::memset(&sm, 0, sizeof(Mat4));
                for (u32 k = 0; k < 4; ++k)
                {
                    if (sw.weights[k] <= 0.0f || sw.joints[k] >= pal.size()) continue;
                    const f32 w = sw.weights[k];
                    const f32* src = &pal[sw.joints[k]].m._11;
                    f32* dst = &sm.m._11;
                    for (u32 e = 0; e < 16; ++e) dst[e] += src[e] * w;
                }
                out[i].position = sm.transformPoint(m.vertices[i].position);
                Vec3 n = sm.transformVector(m.vertices[i].normal);
                out[i].normal = n.lengthSq() > 1e-10f ? n.normalized() : m.vertices[i].normal;
            }
            return out;
        };

        auto runGpuBatch = [&](std::span<const TestClothInput> cloths,
                               const std::function<void(u32, std::vector<FrameInput>&)>& makeFrame,
                               u32 numFrames,
                               const std::function<void(u32, const std::vector<std::vector<content::Vertex>>&, const std::vector<FrameInput>&)>& onReadback,
                               u32 readbackStride = 1) -> std::string
        {
            const usize C = cloths.size();
            struct GpuSlot
            {
                BufferHandle particles, links, fan, map, proxyBinds, state, verts, readback, caps;
                u32 vCount{ 0 }, pCount{ 0 };
                std::vector<world::BodyCapsule> prevCaps;
            };
            std::vector<GpuSlot> slots(C);
            std::vector<InnerLayerInput> lIn(C);
            for (usize ci = 0; ci < C; ++ci)
            {
                const auto& tc = cloths[ci];
                if (!tc.cage.problem.empty() || tc.cage.particles.empty()) return "bad cage: " + tc.cage.problem;
                auto makeSrv = [&](const char* name, const void* data, usize bytes, u32 stride) {
                    BufferDesc d{}; d.size = bytes; d.stride = stride; d.usage = BufferUsage::ShaderResource; d.name = name;
                    return m_device.createBuffer(d, data);
                };
                slots[ci].particles = makeSrv("TestCloth.P", tc.cage.particles.data(), tc.cage.particles.size() * sizeof(world::ClothParticle), sizeof(world::ClothParticle));
                slots[ci].links     = makeSrv("TestCloth.L", tc.cage.links.data(), tc.cage.links.size() * sizeof(world::ClothLink), sizeof(world::ClothLink));
                slots[ci].fan       = makeSrv("TestCloth.F", tc.cage.fan.data(), tc.cage.fan.size() * 4, 4);
                slots[ci].map       = makeSrv("TestCloth.M", tc.cage.particleOf.data(), tc.cage.particleOf.size() * 4, 4);
                if (!tc.cage.proxyBinds.empty())
                    slots[ci].proxyBinds = makeSrv("TestCloth.PB", tc.cage.proxyBinds.data(), tc.cage.proxyBinds.size() * sizeof(world::ClothProxyBind), sizeof(world::ClothProxyBind));
                BufferDesc sd{}; sd.size = tc.cage.particles.size() * kStateStride; sd.stride = kStateStride; sd.usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess; sd.name = "TestCloth.State";
                slots[ci].state = m_device.createBuffer(sd);
                slots[ci].vCount = static_cast<u32>(tc.mesh->vertices.size());
                slots[ci].pCount = static_cast<u32>(tc.cage.particles.size());
                BufferDesc vd{}; vd.size = u64{ slots[ci].vCount } * sizeof(content::Vertex); vd.stride = sizeof(content::Vertex); vd.usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess; vd.name = "TestCloth.Verts";
                slots[ci].verts = m_device.createBuffer(vd);
                BufferDesc rd{}; rd.size = vd.size; rd.usage = BufferUsage::None; rd.memory = MemoryType::Readback; rd.name = "TestCloth.RB";
                slots[ci].readback = m_device.createBuffer(rd);
                BufferDesc cd{}; cd.size = 64 * sizeof(GpuClothCapsule); cd.stride = sizeof(GpuClothCapsule); cd.usage = BufferUsage::ShaderResource; cd.name = "TestCloth.Caps";
                slots[ci].caps = m_device.createBuffer(cd);
                lIn[ci] = { tc.character, tc.comp.layer, slots[ci].pCount };
            }

            std::vector<InnerLayerRange> lRanges;
            std::unordered_map<u64, i32> sMax;
            std::unordered_map<u64, u32> sTot, sStart, sCur;
            const u32 maxInner = planInnerLayerRanges(lIn, lRanges, sMax, sTot, sStart, sCur);

            BufferHandle innerBuf{};
            if (maxInner > 0)
            {
                BufferDesc id{}; id.size = u64{ maxInner } * kInnerPointStride; id.stride = kInnerPointStride; id.usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess; id.name = "TestCloth.Inner";
                innerBuf = m_device.createBuffer(id);
            }
            BufferDesc jd{}; jd.size = (std::max<usize>)(C, 1) * sizeof(GpuClothJob); jd.stride = sizeof(GpuClothJob); jd.usage = BufferUsage::ShaderResource; jd.name = "TestCloth.Jobs";
            BufferHandle jobBuf = m_device.createBuffer(jd);
            const u32 jobSrv = m_device.get(jobBuf).srv;

            WorldViewCB cb{};
            cb.worldTile = { 0, 0, 0, 0 };
            std::vector<FrameInput> fInputs(C);
            std::vector<std::vector<content::Vertex>> readVerts(C);

            for (u32 f = 0; f < numFrames; ++f)
            {
                makeFrame(f, fInputs);
                const bool wantRead = onReadback && ((f % readbackStride == 0) || f + 1 == numFrames);

                for (usize ci = 0; ci < C; ++ci)
                {
                    const auto skinned = cpuSkinMesh(*cloths[ci].mesh, fInputs[ci].palette);
                    m_device.uploads().uploadBuffer(slots[ci].verts, 0, skinned.data(), skinned.size() * sizeof(content::Vertex));
                }

                std::vector<GpuClothJob> jobs(C);
                for (usize ci = 0; ci < C; ++ci)
                {
                    const auto& tc = cloths[ci];
                    const auto& fi = fInputs[ci];
                    const bool known = f > 0 && slots[ci].prevCaps.size() == fi.capsules.size();
                    std::vector<GpuClothCapsule> caps;
                    caps.reserve((std::min<usize>)(fi.capsules.size(), 64) + 1);
                    for (usize k = 0; k < fi.capsules.size() && k < 64; ++k)
                        caps.push_back({ fi.capsules[k].a, fi.capsules[k].radius, fi.capsules[k].b, 0.0f,
                                         known ? slots[ci].prevCaps[k].a : fi.capsules[k].a, 0.0f,
                                         known ? slots[ci].prevCaps[k].b : fi.capsules[k].b, 0.0f });
                    const u32 capCount = static_cast<u32>(caps.size());
                    if (caps.empty()) caps.push_back({});
                    m_device.uploads().uploadBuffer(slots[ci].caps, 0, caps.data(), caps.size() * sizeof(GpuClothCapsule));
                    slots[ci].prevCaps = fi.capsules;

                    CageBindings bind{};
                    bind.particleCount = slots[ci].pCount;
                    bind.vertexCount   = slots[ci].vCount;
                    bind.particleSrv   = m_device.get(slots[ci].particles).srv;
                    bind.linkSrv       = m_device.get(slots[ci].links).srv;
                    bind.fanSrv        = m_device.get(slots[ci].fan).srv;
                    bind.mapSrv        = m_device.get(slots[ci].map).srv;
                    bind.proxyBindSrv  = slots[ci].proxyBinds.isValid() ? m_device.get(slots[ci].proxyBinds).srv : kInvalidIndex;
                    bind.twoSided      = tc.cage.twoSided;
                    bind.colorStart    = tc.cage.colorStart;

                    const u32 innerUav = innerBuf.isValid() ? m_device.get(innerBuf).uav : kInvalidIndex;
                    fillClothJob(jobs[ci], tc.comp, bind, fi.world, { 0, 0, 0 }, fi.dt, fi.wind, fi.time,
                                 0u, m_device.get(slots[ci].state).uav, m_device.get(slots[ci].caps).srv, capCount,
                                 (f == 0 || fi.fresh), fi.clothBlend, innerUav, lRanges[ci].innerStart, lRanges[ci].innerCount, tc.flags);
                }
                m_device.uploads().uploadBuffer(jobBuf, 0, jobs.data(), jobs.size() * sizeof(GpuClothJob));
                m_device.syncUploads();

                RenderGraph graph(m_device);
                graph.reset();
                RGBuffer rgJobs = graph.importBuffer(jobBuf);
                std::vector<RGBuffer> rgVerts(C), rgStates(C), rgRb(C), rgCaps(C);
                for (usize ci = 0; ci < C; ++ci)
                {
                    rgVerts[ci]  = graph.importBuffer(slots[ci].verts);
                    rgStates[ci] = graph.importBuffer(slots[ci].state);
                    rgCaps[ci]   = graph.importBuffer(slots[ci].caps);
                    if (wantRead) rgRb[ci] = graph.importBuffer(slots[ci].readback);
                }
                RGBuffer rgInner = innerBuf.isValid() ? graph.importBuffer(innerBuf) : RGBuffer{};

                struct PassData { RGBuffer jobs; std::vector<RGBuffer> verts, states, caps; RGBuffer inner; };
                graph.addPass<PassData>("ClothSelfTest", RGQueue::Graphics,
                    [&](RGBuilder& b, PassData& d) {
                        b.computePass();
                        b.sideEffect();
                        d.jobs = b.read(rgJobs, RGAccess::ShaderRead);
                        for (usize ci = 0; ci < C; ++ci)
                        {
                            d.verts.push_back(b.write(rgVerts[ci], RGAccess::UnorderedAccess));
                            d.states.push_back(b.write(rgStates[ci], RGAccess::UnorderedAccess));
                            d.caps.push_back(b.read(rgCaps[ci], RGAccess::ShaderRead));
                        }
                        if (innerBuf.isValid()) d.inner = b.write(rgInner, RGAccess::UnorderedAccess);
                    },
                    [this, cb, C, jobSrv, &slots, &cloths, &lRanges, innerValid = innerBuf.isValid()](const PassData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        for (u32 ci = 0; ci < static_cast<u32>(C); ++ci)
                        {
                            u32 args[3] = { jobSrv, ctx.uav(d.verts[ci]), ci };
                            constexpr u32 kStep1kMaxParticles = 768u;
                            const bool use1k = slots[ci].pCount <= kStep1kMaxParticles && !cloths[ci].forceStep2k;
                            cmd.setPipeline(use1k ? m_step1k : m_step);
                            cmd.setViewConstants(cb);
                            cmd.setPushConstants(args, 3);
                            cmd.dispatch(1);
                            cmd.uavBarrier(ctx.buffer(d.states[ci]).resource.Get());

                            if (innerValid && lRanges[ci].gatherAfter)
                            {
                                u32 gArgs[4] = { jobSrv, ctx.uav(d.inner), ci, lRanges[ci].gatherOffset };
                                cmd.setPipeline(m_gatherLayer);
                                cmd.setPushConstants(gArgs, 4);
                                cmd.dispatch((slots[ci].pCount + 63) / 64);
                                cmd.uavBarrier(ctx.buffer(d.inner).resource.Get());
                            }

                            cmd.setPipeline(m_write);
                            cmd.setPushConstants(args, 3);
                            cmd.dispatch((slots[ci].vCount + 63) / 64);
                            cmd.uavBarrier(ctx.buffer(d.verts[ci]).resource.Get());
                        }
                    });

                if (wantRead)
                {
                    struct CopyData { std::vector<RGBuffer> src, dst; };
                    graph.addPass<CopyData>("ClothSelfTestReadback", RGQueue::Graphics,
                        [&](RGBuilder& b, CopyData& d) {
                            b.sideEffect();
                            for (usize ci = 0; ci < C; ++ci)
                            {
                                d.src.push_back(b.read(rgVerts[ci], RGAccess::CopySource));
                                d.dst.push_back(b.write(rgRb[ci], RGAccess::CopyDest));
                            }
                        },
                        [C](const CopyData& d, RGContext& ctx) {
                            ctx.cmd.flushBarriers();
                            for (usize ci = 0; ci < C; ++ci)
                                ctx.cmd.native()->CopyResource(ctx.buffer(d.dst[ci]).resource.Get(), ctx.buffer(d.src[ci]).resource.Get());
                        });
                }

                graph.execute();
                m_device.waitIdle();  // isolated self-test only
                m_device.uploads().reclaim();

                if (wantRead)
                {
                    for (usize ci = 0; ci < C; ++ci)
                    {
                        readVerts[ci].resize(slots[ci].vCount);
                        std::memcpy(readVerts[ci].data(), m_device.get(slots[ci].readback).mapped, slots[ci].vCount * sizeof(content::Vertex));
                    }
                    onReadback(f, readVerts, fInputs);
                }
            }

            if (jobBuf.isValid()) m_device.destroy(jobBuf);
            if (innerBuf.isValid()) m_device.destroy(innerBuf);
            for (auto& s : slots)
            {
                for (BufferHandle b : { s.particles, s.links, s.fan, s.map, s.proxyBinds, s.state, s.verts, s.readback, s.caps })
                    if (b.isValid()) m_device.destroy(b);
            }
            return {};
        };

        auto capsuleDist = [](const Vec3& p, const world::BodyCapsule& c) -> f32 {
            const Vec3 ab = c.b - c.a;
            const f32 t = std::clamp(Vec3::dot(p - c.a, ab) / (std::max)(ab.lengthSq(), 1e-8f), 0.0f, 1.0f);
            return (p - (c.a + ab * t)).length() - c.radius;
        };

        // Ensure hero creature body + coat assets exist in AssetDatabase
        (void)world::loadBuiltinCreature(m_assets, content::AssetDatabase::idFromPath(world::kCreatureMesh));
        (void)world::loadBuiltinCreature(m_assets, content::AssetDatabase::idFromPath(world::kCreatureSkeleton));
        (void)world::loadBuiltinCreature(m_assets, content::AssetDatabase::idFromPath(world::kCreatureIdle));
        const u64 coatSkelId = content::AssetDatabase::idFromPath(anim::kHeroCoatSkeleton);
        if (!m_assets.skeleton(coatSkelId)) (void)m_assets.addSkeleton(anim::kHeroCoatSkeleton, anim::makeHeroCoatSkeleton());
        const content::MeshAsset* bodyMesh = m_assets.mesh(content::AssetDatabase::idFromPath(world::kCreatureMesh));
        const content::SkeletonAsset* coatSkel = m_assets.skeleton(coatSkelId);
        if (!bodyMesh || !coatSkel) return "failed to load creature body or coat skeleton";

        std::vector<u32> legJoints;
        for (const char* name : { "ThighR", "ShinR", "ThighL", "ShinL" })
            if (const i32 b = coatSkel->findBone(name); b >= 0) legJoints.push_back(static_cast<u32>(b));

        // Build Hero Coat mesh + initial paint from bone weights via T23.2 Garment tool
        const content::MeshData coatMeshData = anim::makeHeroCoatMesh();
        const u64 testCoatMeshId = m_assets.addMesh("selftest://cloth/hero_coat", "SelfTest Hero Coat", coatMeshData, false);
        const content::MeshAsset* coatMeshAsset = m_assets.mesh(testCoatMeshId);
        if (!coatMeshAsset) return "failed to register selftest hero coat mesh";

        content::GarmentRecipe coatRecipe{};
        coatRecipe.name = "HeroCoatTest";
        coatRecipe.margin = world::kClothDefaultMargin;
        coatRecipe.bones = { "CoatFR_1", "CoatR_1", "CoatBR_1", "CoatBackR_1", "CoatBackL_1", "CoatBL_1", "CoatL_1", "CoatFL_1" };
        std::vector<f32> freedom, stiffness, bodyDist;
        content::computeGarmentPaint(coatMeshData, coatSkel, nullptr, coatRecipe, {}, freedom, stiffness, bodyDist);
        world::ClothBuildOptions buildOpt{};
        buildOpt.stiffness    = stiffness;
        buildOpt.bodyDistance = bodyDist;
        buildOpt.allowProxy   = true;
        buildOpt.maxParticles = world::kClothDefaultProxyMaxParticles;

        // =========================================================================
        // TEST 0B: Paint hash cached once + invalidates on paintRevision/mesh change (Item 5)
        // =========================================================================
        {
            world::ClothComponent c{};
            c.paint = world::packClothPaint(freedom);
            const u64 beforeHashes = m_paintHashes;
            const u64 k1 = computeCageKey(c, *coatMeshAsset);
            for (u32 i = 0; i < 40; ++i)
                if (computeCageKey(c, *coatMeshAsset) != k1) return "computeCageKey unstable across repeated calls";
            if (m_paintHashes != beforeHashes + 1)
                return std::format("paint was re-hashed {} times across 41 identical calls (expected 1)", m_paintHashes - beforeHashes);
            // In-place edit + paintRevision bump MUST rehash once
            c.paint[0] = (c.paint[0] == 'A') ? 'B' : 'A';
            ++c.paintRevision;
            const u64 k2 = computeCageKey(c, *coatMeshAsset);
            if (k2 == k1 || m_paintHashes != beforeHashes + 2)
                return "computeCageKey did not invalidate after paintRevision bump";
        }

        // =========================================================================
        // TEST 0C: Per-cage pierceCache invalidates when Rig bodies are edited (Item 6)
        // =========================================================================
        {
            const std::string pSkelPath = "selftest://cloth/pierce_skel";
            content::SkeletonAsset pSkel{};
            pSkel.name = "PierceSkel";
            content::BoneInfo b0{};
            b0.name = "Spine"; b0.parentIndex = -1; b0.restPosition = { 0, 0, 0 }; b0.inverseBindMatrix = Mat4::identity();
            pSkel.bones.push_back(b0);
            const u64 pSkelId = m_assets.addSkeleton(pSkelPath, pSkel);
            const content::MeshData pSheet = world::makeClothSheet(0.8f, 0.8f, 8, 8);
            const u64 pMeshId = m_assets.addMesh("selftest://cloth/pierce_sheet", "PierceSheet", pSheet, false);
            content::MeshData pBodyData = world::makeClothSheet(0.2f, 0.2f, 2, 2);
            pBodyData.skinWeights.resize(pBodyData.vertices.size());
            for (auto& sw : pBodyData.skinWeights) { sw.joints[0] = 0; sw.weights[0] = 1.0f; }
            const u64 pBodyId = m_assets.addMesh("selftest://cloth/pierce_body", "PierceBody", pBodyData, false);

            // Author a Rig capsule that pierces straight through the sheet at z = 0 (from z = -0.3 to +0.3).
            content::RigAsset rig{};
            rig.name = "PierceRig"; rig.skeleton = pSkelPath; rig.path = "Content/Rigs/selftest_pierce.achrig";
            rig.bodies.push_back({ "Spine", { 0.0f, -0.4f, -0.3f }, { 0.0f, -0.4f, 0.3f }, 0.06f });
            (void)m_assets.setRig(rig);

            world::SkinnedMeshComponent bSk{};
            bSk.skeleton.id = pSkelId;
            bSk.skinMatrices = { Mat4::identity() };
            const Body b{ &bSk, m_assets.mesh(pBodyId), Mat4::identity(), 999ull };
            std::unordered_map<u64, u64> cache;
            std::vector<world::BodyCapsule> caps;
            gatherBodyCapsules(*m_assets.mesh(pMeshId), Mat4::identity(), 1ull, 1.0f, cache, std::span(&b, 1), caps);
            if (!caps.empty()) return "piercing capsule was not filtered by gatherBodyCapsules";

            // Edit the Rig so the capsule no longer pierces the sheet (moved to z = 0.2..0.4): rig revision bumps!
            if (content::RigAsset* er = m_assets.editRig(pSkelId))
            {
                er->bodies[0].from = { 0.0f, -0.4f, 0.20f };
                er->bodies[0].to   = { 0.0f, -0.4f, 0.40f };
                m_assets.rigChanged(pSkelId);
            }
            gatherBodyCapsules(*m_assets.mesh(pMeshId), Mat4::identity(), 1ull, 1.0f, cache, std::span(&b, 1), caps);
            if (caps.size() != 1u) return "pierceCache failed to invalidate after Rig body edit";
        }

        // =========================================================================
        // TEST 0D: Unified ClothStep1kCS vs ClothStepCS parity (Item 3)
        // Same cloth + wind + body capsule + friction simulated via 1-per-thread and 2-per-thread -> < 0.01 mm!
        // =========================================================================
        f32 stepParityMm = 0.0f;
        {
            const content::MeshData sheet = world::makeClothSheet(0.8f, 1.0f, 12, 16);
            const std::vector<f32> sFree = world::clothDefaultFreedom(sheet.vertices, 0.0f);
            auto runPath = [&](bool force2k) -> std::vector<content::Vertex> {
                TestClothInput tci{};
                tci.mesh = &sheet;
                tci.cage = world::makeCloth(sheet.vertices, sheet.indices, sFree);
                tci.forceStep2k = force2k;
                tci.comp.friction = 0.35f;
                tci.comp.margin   = 0.025f;
                tci.comp.steps    = world::kClothDefaultSteps;
                std::vector<content::Vertex> outV;
                (void)runGpuBatch(std::span(&tci, 1),
                    [](u32 f, std::vector<FrameInput>& fi) {
                        fi[0].dt = 1.0f / 60.0f;
                        fi[0].time = static_cast<f32>(f) * (1.0f / 60.0f);
                        fi[0].world = Mat4::translation({ 0, 1.5f, 0 });
                        fi[0].wind = { 0.5f, 0.0f, 4.0f };
                        const f32 z = 0.06f + 0.08f * std::sin(static_cast<f32>(f) * 0.15f);
                        fi[0].capsules = { { 0u, { -0.25f, 1.05f, z }, { 0.25f, 1.05f, z }, 0.09f } };
                    },
                    30,
                    [&](u32, const std::vector<std::vector<content::Vertex>>& out, const std::vector<FrameInput>&) { outV = out[0]; },
                    30);
                return outV;
            };
            const auto v1k = runPath(false);
            const auto v2k = runPath(true);
            if (v1k.size() != v2k.size() || v1k.empty()) return "Step1k vs Step2k parity produced empty output";
            for (usize i = 0; i < v1k.size(); ++i)
                stepParityMm = (std::max)(stepParityMm, (v1k[i].position - v2k[i].position).length() * 1000.0f);
            if (stepParityMm > 0.05f)
                return std::format("ClothStep1kCS vs ClothStepCS diverged by {:.3f} mm (> 0.05 mm)", stepParityMm);
        }

        // =========================================================================
        // TEST 1: 600 frames of Idle -> Walk -> Run -> Turn -> Crouch/Fall on Hero Coat
        // Uses shared gatherBodyCapsules + fillClothJob!
        // =========================================================================
        f32 hemLiftCm = 0.0f;
        auto runHero600 = [&](u32 ablationFlags, f32& outWorstLegPenMm, f32& outPenSharePct, f32& outAvgStretchPct, f32& outOver8Pct, f32& outMaxStretchPct, bool& outHasNaN) -> std::string {
            world::Scene sc;
            const ecs::EntityId hero = world::spawnHero(sc, m_assets, { 0, 0, 0 }, 0.0f, false);
            const ecs::EntityId coatEnt = anim::attachHeroCoat(sc, m_assets, hero);
            auto& cc = sc.registry().get<world::CharacterControllerComponent>(hero);
            cc.enablePlayerInput = false;
            auto& db = sc.registry().get<world::DynamicBonesComponent>(coatEnt);
            db.enabled = false;

            physics::SimPhysics phys;
            TestClothInput tci{};
            tci.mesh  = &coatMeshData;
            tci.cage  = world::makeCloth(coatMeshData.vertices, coatMeshData.indices, freedom, buildOpt);
            tci.flags = ablationFlags;
            content::GarmentRecipe coat{};
            content::applyFabric(coat, content::GarmentFabric::Coat);
            content::applyGarmentPhysics(tci.comp, coat);
            f32 hemRest = 1e9f;
            for (const content::Vertex& v : coatMeshData.vertices) hemRest = (std::min)(hemRest, v.position.y);
            std::vector<u32> hem;
            for (u32 i = 0; i < coatMeshData.vertices.size() / 2; ++i)
                if (coatMeshData.vertices[i].position.y < hemRest + 0.03f) hem.push_back(i);
            f64 hemSum = 0.0;
            u32 hemFrames = 0;

            std::vector<std::pair<u32, u32>> stretchEdges;
            std::vector<f32> restLens;
            for (const world::ClothLink& l : tci.cage.links)
            {
                if (l.rest <= 0.0f) continue;
                const u32 pa = l.ends & 0xFFFFu, pb = l.ends >> 16;
                stretchEdges.emplace_back(tci.cage.particles[pa].vertex, tci.cage.particles[pb].vertex);
                restLens.push_back(l.rest);
            }

            std::unordered_map<u64, u64> pierceCache;
            outWorstLegPenMm = 0.0f;
            outPenSharePct   = 0.0f;
            outMaxStretchPct = 0.0f;
            outHasNaN        = false;
            u64 totalChecked = 0, totalPenVerts = 0;
            f64 stretchSumPct = 0.0;
            u64 stretchCount = 0, stretchOver8 = 0;

            constexpr f32 dt = 1.0f / 60.0f;
            const std::string err = runGpuBatch(std::span(&tci, 1),
                [&](u32 f, std::vector<FrameInput>& fi) {
                    const f32 t = static_cast<f32>(f) * dt;
                    cc.aiJump = false;
                    if (f < 100)       cc.aiMove = { 0, 0, 0 };
                    else if (f < 200)  cc.aiMove = { 0, 0, 1.6f };
                    else if (f < 350)  cc.aiMove = { 0, 0, 5.2f };
                    else if (f < 450)  { const f32 ang = static_cast<f32>(f - 350) * 0.04f; cc.aiMove = { std::sin(ang) * 4.5f, 0, std::cos(ang) * 4.5f }; }
                    else if (f < 530)  { cc.aiMove = { 0, 0, 3.0f }; cc.aiJump = (f == 455); }
                    else               cc.aiMove = { 0, 0, 0 };

                    phys.step(sc, dt);
                    world::updateHeroes(sc, m_assets, dt, { 0, 0, 1 });
                    anim::updateSceneAnimations(sc, m_assets, dt, true, nullptr, true, nullptr);
                    sc.updateTransforms();

                    const Mat4 coatWorld = sc.transform(coatEnt).world;
                    const auto& coatSk = sc.registry().get<world::SkinnedMeshComponent>(coatEnt);
                    ecs::EntityId bodyEnt = ecs::kNullEntity;
                    for (const ecs::EntityId c : sc.childrenOf(hero))
                        if (sc.name(c) == "Creature Body") { bodyEnt = c; break; }

                    fi[0].dt      = dt;
                    fi[0].time    = t;
                    fi[0].world   = coatWorld;
                    fi[0].palette = coatSk.skinMatrices;
                    fi[0].wind    = { 1.5f, 0.0f, 0.5f };
                    fi[0].capsules.clear();
                    if (sc.isValid(bodyEnt))
                    {
                        const auto& bSk = sc.registry().get<world::SkinnedMeshComponent>(bodyEnt);
                        const Body b{ &bSk, bodyMesh, sc.transform(bodyEnt).world, bodyEnt.pack() };
                        gatherBodyCapsules(*coatMeshAsset, coatWorld, coatEnt.pack(), tci.cage.reach, pierceCache, std::span(&b, 1), fi[0].capsules);
                    }
                },
                600,
                [&](u32 f, const std::vector<std::vector<content::Vertex>>& out, const std::vector<FrameInput>& fi) {
                    const auto& verts = out[0];
                    const Mat4& W = fi[0].world;
                    for (usize i = 0; i < verts.size(); ++i)
                    {
                        const Vec3& p = verts[i].position;
                        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) { outHasNaN = true; return; }
                    }
                    if (f >= 130 && f < 450 && !hem.empty())   // walking and running
                    {
                        f32 lift = 0.0f;
                        for (const u32 i : hem) lift += verts[i].position.y - coatMeshData.vertices[i].position.y;
                        hemSum += lift / static_cast<f32>(hem.size());
                        ++hemFrames;
                    }
                    if (f < 20) return;
                    const usize halfV = verts.size() / 2;
                    for (usize i = 0; i < halfV; ++i)
                    {
                        if (freedom[i] <= 0.05f) continue;
                        const Vec3 wp = W.transformPoint(verts[i].position);
                        ++totalChecked;
                        bool pen = false;
                        for (const world::BodyCapsule& cap : fi[0].capsules)
                        {
                            if (std::find(legJoints.begin(), legJoints.end(), cap.joint) == legJoints.end()) continue;
                            const f32 d = capsuleDist(wp, cap);
                            if (d < 0.0f)
                            {
                                pen = true;
                                outWorstLegPenMm = (std::max)(outWorstLegPenMm, -d * 1000.0f);
                            }
                        }
                        if (pen) ++totalPenVerts;
                    }
                    for (usize ei = 0; ei < stretchEdges.size(); ++ei)
                    {
                        const f32 len = (verts[stretchEdges[ei].second].position - verts[stretchEdges[ei].first].position).length();
                        const f32 pct = (std::max)(0.0f, (len - restLens[ei]) / restLens[ei]) * 100.0f;
                        stretchSumPct += pct;
                        ++stretchCount;
                        if (pct > 8.0f) ++stretchOver8;
                        if (pct > outMaxStretchPct) outMaxStretchPct = pct;
                    }
                },
                4);
            hemLiftCm        = hemFrames > 0 ? static_cast<f32>(100.0 * hemSum / hemFrames) : 0.0f;
            outPenSharePct   = totalChecked > 0 ? (100.0f * static_cast<f32>(totalPenVerts) / static_cast<f32>(totalChecked)) : 0.0f;
            outAvgStretchPct = stretchCount > 0 ? static_cast<f32>(stretchSumPct / static_cast<f64>(stretchCount)) : 0.0f;
            outOver8Pct      = stretchCount > 0 ? static_cast<f32>(100.0 * static_cast<f64>(stretchOver8) / static_cast<f64>(stretchCount)) : 0.0f;
            return err;
        };

        f32 worstLegPenMm = 0.0f, penSharePct = 0.0f, avgStretchPct = 0.0f, over8Pct = 0.0f, maxStretchPct = 0.0f;
        bool hasNaN = false;
        if (std::string err = runHero600(0u, worstLegPenMm, penSharePct, avgStretchPct, over8Pct, maxStretchPct, hasNaN); !err.empty()) return "600-frame hero run failed: " + err;
        if (hasNaN) return "600-frame hero coat produced NaN";
        const f32 heroHemCm = hemLiftCm;
        if (heroHemCm > 22.0f) return std::format("the legs throw the hero coat up: hem {:.1f} cm above its pose on average", heroHemCm);
        if (worstLegPenMm > 5.0f || penSharePct > 0.5f)
            return std::format("hero coat penetrated legs over 600 frames: worst {:.2f} mm, share {:.3f}%", worstLegPenMm, penSharePct);
        if (avgStretchPct > 3.0f || over8Pct > 5.0f || maxStretchPct > 80.0f)
            return std::format("hero coat stretched excessively: avg {:.2f}%, >8% share {:.2f}%, worst {:.2f}%", avgStretchPct, over8Pct, maxStretchPct);

        // ABLATION 1: disable capsules -> leg penetration MUST fail!
        f32 ablPenMm = 0.0f, ablPenPct = 0.0f, ablAvgS = 0.0f, ablOver8 = 0.0f, ablStretch = 0.0f;
        bool ablNaN = false;
        if (std::string err = runHero600(1u, ablPenMm, ablPenPct, ablAvgS, ablOver8, ablStretch, ablNaN); !err.empty()) return "ablation(no-capsules) error: " + err;
        if (ablPenMm < 15.0f) return std::format("ablation failed: disabling capsules only penetrated {:.2f} mm (expected >= 15 mm)", ablPenMm);

        // =========================================================================
        // TEST 2: Framerate independence — 30 fps vs 60 fps vs 144 fps over 1.0 s
        // =========================================================================
        const content::MeshData sheet = world::makeClothSheet(0.8f, 1.0f, 12, 16);
        const std::vector<f32> sheetFree = world::clothDefaultFreedom(sheet.vertices, 0.0f);
        auto runSheetAtFps = [&](u32 fps, u32 ablationFlags) -> std::vector<content::Vertex> {
            TestClothInput tci{};
            tci.mesh  = &sheet;
            tci.cage  = world::makeCloth(sheet.vertices, sheet.indices, sheetFree);
            tci.flags = ablationFlags;
            tci.comp.windStrength     = 1.0f;
            tci.comp.stretchStiffness = 0.85f;
            tci.comp.bendStiffness    = 0.70f;
            tci.comp.steps            = world::kClothDefaultSteps;
            std::vector<content::Vertex> last;
            const f32 dt = 1.0f / static_cast<f32>(fps);
            (void)runGpuBatch(std::span(&tci, 1),
                [&](u32 f, std::vector<FrameInput>& fi) {
                    fi[0].dt    = dt;
                    fi[0].time  = static_cast<f32>(f) * dt;
                    fi[0].world = Mat4::translation({ 0.0f, 1.5f, 0.0f });
                    fi[0].wind  = { 0.0f, 0.0f, 3.0f };
                },
                fps,
                [&](u32, const std::vector<std::vector<content::Vertex>>& out, const std::vector<FrameInput>&) { last = out[0]; },
                fps);
            return last;
        };
        const auto v30  = runSheetAtFps(30, 0u);
        const auto v60  = runSheetAtFps(60, 0u);
        const auto v144 = runSheetAtFps(144, 0u);
        auto rmsDiffMm = [](const std::vector<content::Vertex>& a, const std::vector<content::Vertex>& b) -> f32 {
            f64 s2 = 0.0;
            for (usize i = 0; i < a.size(); ++i) s2 += static_cast<f64>((a[i].position - b[i].position).lengthSq());
            return static_cast<f32>(std::sqrt(s2 / static_cast<f64>((std::max<usize>)(a.size(), 1)))) * 1000.0f;
        };
        const f32 diff30_60  = rmsDiffMm(v30, v60);
        const f32 diff144_60 = rmsDiffMm(v144, v60);
        if (diff30_60 > 35.0f || diff144_60 > 35.0f)
            return std::format("framerate divergence after 1.0 s: 30vs60={:.1f} mm, 144vs60={:.1f} mm (> 35 mm)", diff30_60, diff144_60);

        // ABLATION 2: disable tethers on soft stretching cloth -> excessive stretch MUST occur!
        {
            auto checkStretch = [&](u32 flags) -> f32 {
                TestClothInput tci{};
                tci.mesh  = &sheet;
                tci.cage  = world::makeCloth(sheet.vertices, sheet.indices, sheetFree);
                tci.flags = flags;
                tci.comp.stretchStiffness = 0.0f;
                tci.comp.gravity          = 3.0f;
                tci.comp.steps            = 6;
                f32 minY = 0.0f;
                (void)runGpuBatch(std::span(&tci, 1),
                    [](u32 f, std::vector<FrameInput>& fi) { fi[0].dt = 1.0f / 60.0f; fi[0].time = f / 60.0f; fi[0].world = Mat4::translation({ 0, 2.0f, 0 }); },
                    45,
                    [&](u32, const std::vector<std::vector<content::Vertex>>& out, const std::vector<FrameInput>&) {
                        for (const auto& v : out[0]) minY = (std::min)(minY, v.position.y);
                    },
                    45);
                return (-minY - 1.0f) * 100.0f;
            };
            const f32 withTether = checkStretch(0u);
            const f32 noTether   = checkStretch(2u);
            if (withTether > 4.0f) return std::format("tether check stretched {:.1f}%", withTether);
            if (noTether < withTether + 10.0f) return std::format("ablation failed: removing tethers only stretched {:.1f}% vs {:.1f}%", noTether, withTether);
        }

        // =========================================================================
        // TEST 3: Layered Cloth (2 characters x 2 layers — verifies both non-penetration & char isolation!)
        // =========================================================================
        auto runLayered = [&](u32 outerFlags, f32& outWorstPenMm) -> std::string {
            const content::MeshData innerSheet = world::makeClothSheet(0.6f, 0.8f, 12, 16);
            const content::MeshData outerSheet = world::makeClothSheet(0.6f, 0.8f, 12, 16);
            const auto fIn  = world::clothDefaultFreedom(innerSheet.vertices, 0.0f);
            const auto fOut = world::clothDefaultFreedom(outerSheet.vertices, 0.0f);
            // Put character 1 (dummy) ahead of character 2 so character 2 exercises non-zero innerStart on GPU!
            std::vector<TestClothInput> batch(4);
            for (u32 ch = 0; ch < 2; ++ch)
            {
                const usize idxIn  = ch;          // layer 0: indices 0, 1
                const usize idxOut = 2 + ch;      // layer 1: indices 2, 3
                batch[idxIn].character  = 10 + ch;
                batch[idxIn].mesh       = &innerSheet;
                batch[idxIn].cage       = world::makeCloth(innerSheet.vertices, innerSheet.indices, fIn);
                batch[idxIn].comp.layer = 0; batch[idxIn].comp.thickness = 2.0f; batch[idxIn].comp.windStrength = 0.2f;

                batch[idxOut].character  = 10 + ch;
                batch[idxOut].mesh       = &outerSheet;
                batch[idxOut].cage       = world::makeCloth(outerSheet.vertices, outerSheet.indices, fOut);
                batch[idxOut].comp.layer = 1; batch[idxOut].comp.layerGap = 0.012f; batch[idxOut].comp.thickness = 2.0f; batch[idxOut].comp.windStrength = 1.0f;
                batch[idxOut].flags      = outerFlags;
            }

            outWorstPenMm = 0.0f;
            return runGpuBatch(batch,
                [](u32 f, std::vector<FrameInput>& fi) {
                    const f32 t = static_cast<f32>(f) * (1.0f / 60.0f);
                    for (u32 ch = 0; ch < 2; ++ch)
                    {
                        const f32 x = static_cast<f32>(ch) * 3.0f;
                        fi[ch].dt = fi[2 + ch].dt = 1.0f / 60.0f;
                        fi[ch].time = fi[2 + ch].time = t;
                        fi[ch].world     = Mat4::translation({ x, 1.5f, 0.0f });
                        fi[2 + ch].world = Mat4::translation({ x, 1.5f, 0.014f });
                        fi[ch].wind      = { 0.0f, 0.0f, 0.0f };
                        fi[2 + ch].wind  = { 0.0f, 0.0f, -8.0f };
                    }
                },
                60,
                [&](u32 f, const std::vector<std::vector<content::Vertex>>& out, const std::vector<FrameInput>& fi) {
                    if (f < 15) return;
                    const usize half = innerSheet.vertices.size() / 2;
                    for (u32 ch = 0; ch < 2; ++ch)
                        for (usize i = 0; i < half; ++i)
                        {
                            if (fOut[i] <= 0.0f) continue;
                            const Vec3 pOut = fi[2 + ch].world.transformPoint(out[2 + ch][i].position);
                            const Vec3 pIn  = fi[ch].world.transformPoint(out[ch][i].position);
                            const f32 pen = (pIn.z - pOut.z) * 1000.0f;
                            outWorstPenMm = (std::max)(outWorstPenMm, pen);
                        }
                },
                5);
        };
        f32 layerPenMm = 0.0f, layerAblPenMm = 0.0f;
        if (std::string err = runLayered(0u, layerPenMm); !err.empty()) return "layered cloth failed: " + err;
        if (layerPenMm > 1.0f) return std::format("outer cloth layer penetrated inner by {:.2f} mm", layerPenMm);
        if (std::string err = runLayered(4u, layerAblPenMm); !err.empty()) return "layered ablation failed: " + err;
        if (layerAblPenMm < 15.0f) return std::format("ablation failed: disabling inner layer collision only penetrated {:.2f} mm", layerAblPenMm);

        // =========================================================================
        // TEST 4: Coarse Proxy Simulation at 5,000 and 50,000 vertices
        // =========================================================================
        f32 proxy5kDrop = 0.0f, proxy50kDrop = 0.0f;
        u32 proxy5kParts = 0, proxy50kParts = 0;
        for (const auto& [cols, rows, outDrop, outParts] : { std::tuple{ 64u, 38u, &proxy5kDrop, &proxy5kParts },
                                                              std::tuple{ 200u, 124u, &proxy50kDrop, &proxy50kParts } })
        {
            const content::MeshData hiCoat = anim::makeHeroCoatMesh(cols, rows);
            std::vector<f32> hiFree, hiStiff, hiDist;
            content::computeGarmentPaint(hiCoat, coatSkel, nullptr, coatRecipe, {}, hiFree, hiStiff, hiDist);
            world::ClothBuildOptions pOpt{};
            pOpt.allowProxy   = true;
            pOpt.maxParticles = world::kClothDefaultProxyMaxParticles;
            TestClothInput tci{};
            tci.mesh = &hiCoat;
            tci.cage = world::makeCloth(hiCoat.vertices, hiCoat.indices, hiFree, pOpt);
            if (!tci.cage.problem.empty() || !tci.cage.isProxy)
                return std::format("{}v proxy build failed: {}", hiCoat.vertices.size(), tci.cage.problem);
            *outParts = static_cast<u32>(tci.cage.particles.size());
            std::vector<content::Vertex> finalV;
            if (std::string err = runGpuBatch(std::span(&tci, 1),
                [](u32 f, std::vector<FrameInput>& fi) { fi[0].dt = 1.0f / 60.0f; fi[0].time = f / 60.0f; fi[0].wind = { 0, 0, -4.0f }; },
                30,
                [&](u32, const std::vector<std::vector<content::Vertex>>& out, const std::vector<FrameInput>&) { finalV = out[0]; },
                30); !err.empty()) return err;
            f32 maxDisp = 0.0f, maxPinnedDisp = 0.0f;
            for (usize i = 0; i < finalV.size(); ++i)
            {
                const Vec3& p = finalV[i].position;
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return "proxy produced NaN";
                const f32 d = (p - hiCoat.vertices[i].position).length();
                if (hiFree[i] <= 1e-5f) maxPinnedDisp = (std::max)(maxPinnedDisp, d);
                else maxDisp = (std::max)(maxDisp, d);
            }
            if (maxPinnedDisp > 1e-5f) return std::format("proxy moved pinned seam by {:.4f} mm", maxPinnedDisp * 1000.0f);
            if (maxDisp < 0.01f) return std::format("proxy {}v did not move under gravity/wind", hiCoat.vertices.size());
            *outDrop = maxDisp * 1000.0f;
        }

        // =========================================================================
        // TEST 5: Far LOD Transition Cloth -> Dynamic Bones -> Cloth via REAL evaluateLods()! (Item 2)
        // =========================================================================
        auto runLodTransition = [&](bool smoothTransition, f32& outMaxStepOutMm, f32& outMaxStepBackMm) -> std::string {
            m_lods.clear();
            world::Scene sc;
            const ecs::EntityId hero = world::spawnHero(sc, m_assets, { 0, 0, 0 }, 0.0f, false);
            const ecs::EntityId coatEnt = anim::attachHeroCoat(sc, m_assets, hero);
            auto& cc = sc.registry().get<world::CharacterControllerComponent>(hero);
            cc.enablePlayerInput = false;

            auto& clothComp = sc.registry().emplace<world::ClothComponent>(coatEnt);
            clothComp.lodDistance   = 20.0f;
            clothComp.lodTransition = smoothTransition ? 0.50f : 0.05f;
            clothComp.fallbackMode  = 0;
            clothComp.margin        = world::kClothDefaultMargin;

            physics::SimPhysics phys;
            TestClothInput tci{};
            tci.mesh = &coatMeshData;
            tci.cage = world::makeCloth(coatMeshData.vertices, coatMeshData.indices, freedom, buildOpt);
            tci.comp = clothComp;

            std::unordered_map<u64, u64> pierceCache;
            outMaxStepOutMm  = 0.0f;
            outMaxStepBackMm = 0.0f;
            std::vector<Vec3> prevLocalPos;
            constexpr f32 dt = 1.0f / 60.0f;
            f32 prevBlend = 1.0f;

            // Frames 0..59: camera at 5 m (cloth=1); 60..119: camera at 40 m (cloth->DynBones);
            // 120..149: stay far (DynBones); 150..209: camera at 5 m (DynBones->cloth).
            const std::string lodErr = runGpuBatch(std::span(&tci, 1),
                [&](u32 f, std::vector<FrameInput>& fi) {
                    const bool wantCloth = (f < 60) || (f >= 150);
                    const DVec3 camPos{ 0.0, 1.5, wantCloth ? 5.0 : 40.0 };
                    f32 curBlend = 1.0f;
                    if (smoothTransition)
                    {
                        sc.updateTransforms();
                        evaluateLods(sc, camPos, dt, kMaxCloths, true);
                        curBlend = blendFor(coatEnt.pack());
                    }
                    else
                    {
                        // Ablation: bypass evaluateLods with an instant hard cut!
                        curBlend = wantCloth ? 1.0f : 0.0f;
                        sc.registry().get<world::DynamicBonesComponent>(coatEnt).suppressedByCloth = wantCloth;
                    }
                    fi[0].fresh = (prevBlend <= 1e-4f) && (curBlend > 1e-4f);
                    prevBlend = curBlend;

                    cc.aiMove = { 0, 0, 0.0f };
                    phys.step(sc, dt);
                    world::updateHeroes(sc, m_assets, dt, { 0, 0, 1 });
                    anim::updateSceneAnimations(sc, m_assets, dt, true, nullptr, true, nullptr);
                    sc.updateTransforms();

                    const Mat4 coatWorld = sc.transform(coatEnt).world;
                    const auto& coatSk = sc.registry().get<world::SkinnedMeshComponent>(coatEnt);
                    ecs::EntityId bodyEnt = ecs::kNullEntity;
                    for (const ecs::EntityId c : sc.childrenOf(hero))
                        if (sc.name(c) == "Creature Body") { bodyEnt = c; break; }

                    fi[0].dt         = dt;
                    fi[0].time       = static_cast<f32>(f) * dt;
                    fi[0].world      = coatWorld;
                    fi[0].palette    = coatSk.skinMatrices;
                    fi[0].clothBlend = curBlend;
                    fi[0].wind       = { 1.6f, 0.0f, 0.5f };
                    fi[0].capsules.clear();
                    if (sc.isValid(bodyEnt))
                    {
                        const auto& bSk = sc.registry().get<world::SkinnedMeshComponent>(bodyEnt);
                        const Body b{ &bSk, bodyMesh, sc.transform(bodyEnt).world, bodyEnt.pack() };
                        gatherBodyCapsules(*coatMeshAsset, coatWorld, coatEnt.pack(), tci.cage.reach, pierceCache, std::span(&b, 1), fi[0].capsules);
                    }
                },
                210,
                [&](u32 f, const std::vector<std::vector<content::Vertex>>& out, const std::vector<FrameInput>&) {
                    const auto& verts = out[0];
                    if (prevLocalPos.size() == verts.size())
                    {
                        f32 frameMaxStepMm = 0.0f;
                        for (usize i = 0; i < verts.size(); ++i)
                            frameMaxStepMm = (std::max)(frameMaxStepMm, (verts[i].position - prevLocalPos[i]).length() * 1000.0f);
                        if (f >= 60 && f < 120)  outMaxStepOutMm  = (std::max)(outMaxStepOutMm, frameMaxStepMm);
                        if (f >= 150 && f < 210) outMaxStepBackMm = (std::max)(outMaxStepBackMm, frameMaxStepMm);
                    }
                    prevLocalPos.resize(verts.size());
                    for (usize i = 0; i < verts.size(); ++i) prevLocalPos[i] = verts[i].position;
                },
                1);
            return lodErr;
        };
        f32 lodOutMm = 0.0f, lodBackMm = 0.0f, ablOutMm = 0.0f, ablBackMm = 0.0f;
        if (std::string err = runLodTransition(true, lodOutMm, lodBackMm); !err.empty()) return "LOD transition failed: " + err;
        if (lodOutMm > 25.0f || lodBackMm > 25.0f)
            return std::format("LOD transition jumped: cloth->bones {:.1f} mm, bones->cloth {:.1f} mm (> 25 mm)", lodOutMm, lodBackMm);
        if (std::string err = runLodTransition(false, ablOutMm, ablBackMm); !err.empty()) return "LOD ablation failed: " + err;
        if (ablOutMm < lodOutMm + 15.0f)
            return std::format("ablation failed: instant LOD cut only stepped {:.1f} mm vs smooth {:.1f} mm", ablOutMm, lodOutMm);

        report = std::format(
            "600f hero: hem +{:.1f}cm, legPen={:.2f}mm ({:.3f}%, ablNoCap={:.1f}mm), stretch avg={:.2f}% (>8%={:.2f}%, max={:.1f}%); "
            "step1k/2k parity={:.4f}mm; fps RMS 30v60={:.1f}mm 144v60={:.1f}mm; "
            "2char x 3layer ranges=ok, layers pen={:.2f}mm (abl={:.1f}mm); "
            "proxy 5k={}p/{:.0f}mm 50k={}p/{:.0f}mm; "
            "LOD out={:.1f}mm back={:.1f}mm (ablCut={:.1f}mm/{:.1f}mm)",
            heroHemCm, worstLegPenMm, penSharePct, ablPenMm, avgStretchPct, over8Pct, maxStretchPct,
            stepParityMm, diff30_60, diff144_60,
            layerPenMm, layerAblPenMm,
            proxy5kParts, proxy5kDrop, proxy50kParts, proxy50kDrop,
            lodOutMm, lodBackMm, ablOutMm, ablBackMm);
        return {};
    }
}
