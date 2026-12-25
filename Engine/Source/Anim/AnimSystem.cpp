#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/BodyPlacement.h>
#include <Acheron/Anim/MotionMatch.h>
#include <Acheron/Anim/Face.h>
#include <Acheron/Anim/Ragdoll.h>
#include <Acheron/Anim/ControlRig.h>
#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/Game/Facts.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Hero.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <immintrin.h>
#include <cmath>

namespace acheron::anim
{
    using namespace content;
    using namespace world;

    // T22.1 / T22.4: per-entity persistent zero-allocation animation runtime state.
    struct AnimRuntimeState
    {
        AnimSampleCursor mainCursor;
        std::vector<AnimSampleCursor> layerCursors;
        AnimGraphPlayer graphPlayer;
        DVec3 seenAt{};          // T26.11: where the body was, for one that no controller moves
        Quat seenTurn{};
        ecs::EntityId seenOn{ ecs::kNullEntity };
        DVec3 seenOnAt{};
        Vec3 seenSpeed{};
        bool seen{ false };
        Pose pose;
        Pose layerPose;
        Pose refPose;
        struct LayerMask { std::string name; i32 bone{ -2 }; u64 skeleton{ 0 }; u32 version{ 0 }; std::vector<f32> weights; };
        std::vector<LayerMask> layerMasks;   // by layer, worked out again only when something about them changes
        std::vector<i32> ikChain;
        std::vector<AnimStateChangeEvent> scratchStateEvents;
        // T26.4
        u64 legsOf{ 0 }, aimOf{ 0 };          // what the rigs were made from: skeleton and names
        LegRig legs;
        FeetState feet;
        DVec3 feetAt{};
        ecs::EntityId feetOn{ ecs::kNullEntity };  // what it stood on, and how high that was
        DVec3 feetOnAt{};
        AimRig aimRig;
        AimState aim;
        // T26.7
        u64 faceOf{ 0 };
        FaceRig face;
        std::vector<FaceShape> faceShapes;
        // T26.12: from the pose that was shown to the newest one
        struct Between
        {
            f32 owed{ 0.0f }, next{ -1.0f }, shown{ 0.0f }, span{ 0.0f }, run{ 0.0f };  // s
            std::vector<Mat4> fromSkin, toSkin, fromBones, toBones;
            // Root motion of the last pose that is still to be gone
            Vec3 way{};
            f32 yaw{ 0.0f }, left{ 0.0f };
            // For sharing
            u64 inputs{ 0 }, used{ 0 };  // of its graph: now, and at its last own pose
            DVec3 at{};
            f32 speed{ 0.0f };
            i32 gait{ -1 };          // the speed in steps
        } between;
    };

    const AnimGraphPlayer* inspectEntityAnimGraph(const SkinnedMeshComponent& sk) noexcept
    {
        return sk.animRuntime.ptr ? &sk.animRuntime.ptr->graphPlayer : nullptr;
    }

    AnimGraphPlayer* mutableEntityAnimGraph(SkinnedMeshComponent& sk) noexcept
    {
        return sk.animRuntime.ptr ? &sk.animRuntime.ptr->graphPlayer : nullptr;
    }

    i32 findEntityAnimParam(Scene& scene, const AssetDatabase& assets, ecs::EntityId entity, std::string_view name)
    {
        auto lookup = [&](SkinnedMeshComponent& sk) -> i32 {
            if (sk.animRuntime.ptr && sk.animRuntime.ptr->graphPlayer.graph)
            {
                const u32 idx = sk.animRuntime.ptr->graphPlayer.graph->findParam(name);
                if (idx != kInvalidIndex) return static_cast<i32>(idx);
            }
            if (sk.animGraph.isValid())
            {
                if (const AnimGraphAsset* ga = assets.animGraph(sk.animGraph.id); ga && ga->compiled)
                {
                    if (!sk.animRuntime.ptr) sk.animRuntime.ptr = std::make_unique<AnimRuntimeState>();
                    AnimGraphPlayer& gp = sk.animRuntime.ptr->graphPlayer;
                    if (gp.graphId != ga->id || gp.graphRevision != ga->revision)
                        gp.bind(ga->id, ga->revision, ga->compiled);
                    const u32 idx = ga->compiled->findParam(name);
                    if (idx != kInvalidIndex) return static_cast<i32>(idx);
                }
            }
            return -1;
        };
        if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(entity))
            if (const i32 idx = lookup(*sk); idx >= 0) return idx;
        for (const ecs::EntityId c : scene.childrenOf(entity))
            if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(c))
                if (const i32 idx = lookup(*sk); idx >= 0) return idx;
        return -1;
    }

    void setEntityAnimParamByIndex(Scene& scene, const AssetDatabase& assets, ecs::EntityId entity,
                                   i32 paramIndex, f32 value)
    {
        if (paramIndex < 0) return;
        const u32 idx = static_cast<u32>(paramIndex);
        const CompiledAnimGraph* its = nullptr;  // the index belongs to the first graph (findEntityAnimParam); other parts can have others
        const auto apply = [&](SkinnedMeshComponent& sk) {
            if (!sk.animRuntime.ptr && sk.animGraph.isValid())
            {
                if (const AnimGraphAsset* ga = assets.animGraph(sk.animGraph.id); ga && ga->compiled)
                {
                    sk.animRuntime.ptr = std::make_unique<AnimRuntimeState>();
                    sk.animRuntime.ptr->graphPlayer.bind(ga->id, ga->revision, ga->compiled);
                }
            }
            if (!sk.animRuntime.ptr || !sk.animRuntime.ptr->graphPlayer.graph) return;
            AnimGraphPlayer& gp = sk.animRuntime.ptr->graphPlayer;
            if (!its) its = gp.graph.get();
            if (gp.graph.get() == its) gp.setParam(idx, value);
        };
        if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(entity)) apply(*sk);
        for (const ecs::EntityId c : scene.childrenOf(entity))
            if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(c)) apply(*sk);
    }

    f32 getEntityAnimParamByIndex(const Scene& scene, ecs::EntityId entity, i32 paramIndex, f32 fallback)
    {
        if (paramIndex < 0) return fallback;
        const u32 idx = static_cast<u32>(paramIndex);
        auto readFrom = [&](const SkinnedMeshComponent& sk, f32& out) -> bool {
            if (sk.animRuntime.ptr && sk.animRuntime.ptr->graphPlayer.graph &&
                idx < sk.animRuntime.ptr->graphPlayer.params.size())
            {
                out = sk.animRuntime.ptr->graphPlayer.getParam(idx, fallback);
                return true;
            }
            return false;
        };
        f32 val = fallback;
        auto& reg = const_cast<Scene&>(scene).registry();
        if (const auto* sk = reg.tryGet<SkinnedMeshComponent>(entity); sk && readFrom(*sk, val)) return val;
        for (const ecs::EntityId c : scene.childrenOf(entity))
            if (const auto* sk = reg.tryGet<SkinnedMeshComponent>(c); sk && readFrom(*sk, val)) return val;
        return fallback;
    }

    void setEntityAnimParamFast(SkinnedMeshComponent& sk, const AssetDatabase& assets,
                                AnimParamHandle& handle, std::string_view name, f32 value)
    {
        if (!sk.animRuntime.ptr) sk.animRuntime.ptr = std::make_unique<AnimRuntimeState>();
        AnimGraphPlayer& gp = sk.animRuntime.ptr->graphPlayer;
        const u64 gid = sk.animGraph.id;
        if (gid != 0)
        {
            if (const AnimGraphAsset* ga = assets.animGraph(gid); ga && ga->compiled)
            {
                if (gp.graphId != ga->id || gp.graphRevision != ga->revision)
                    gp.bind(ga->id, ga->revision, ga->compiled);
                if (handle.graphId != ga->id || handle.graphRevision != ga->revision)
                {
                    handle.graphId       = ga->id;
                    handle.graphRevision = ga->revision;
                    handle.index         = ga->compiled->findParam(name);
                }
                if (handle.valid()) { gp.setParam(handle.index, value); return; }
            }
        }
        if (gp.graph && gp.setParamByName(name, value)) return;
        for (auto& [k, v] : sk.pendingGraphParams) if (k == name) { v = value; return; }
        sk.pendingGraphParams.emplace_back(std::string(name), value);
    }

    void setEntityAnimParam(Scene& scene, const AssetDatabase& assets, ecs::EntityId entity,
                            std::string_view name, f32 value)
    {
        const auto apply = [&](SkinnedMeshComponent& sk) {
            if (sk.animRuntime.ptr && sk.animRuntime.ptr->graphPlayer.graph)
            {
                if (sk.animRuntime.ptr->graphPlayer.setParamByName(name, value)) return;
            }
            if (sk.animGraph.isValid())
            {
                if (const AnimGraphAsset* ga = assets.animGraph(sk.animGraph.id); ga && ga->compiled)
                {
                    if (!sk.animRuntime.ptr) sk.animRuntime.ptr = std::make_unique<AnimRuntimeState>();
                    AnimGraphPlayer& gp = sk.animRuntime.ptr->graphPlayer;
                    if (gp.graphId != ga->id || gp.graphRevision != ga->revision)
                        gp.bind(ga->id, ga->revision, ga->compiled);
                    if (gp.setParamByName(name, value)) return;
                }
            }
            for (auto& [k, v] : sk.pendingGraphParams) if (k == name) { v = value; return; }
            sk.pendingGraphParams.emplace_back(std::string(name), value);
        };
        if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(entity)) apply(*sk);
        for (const ecs::EntityId c : scene.childrenOf(entity))
            if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(c)) apply(*sk);
    }

    void setEntityAnimTrigger(Scene& scene, const AssetDatabase& assets, ecs::EntityId entity, std::string_view name)
    {
        setEntityAnimParam(scene, assets, entity, name, 1.0f);
    }

    f32 getEntityAnimParam(const Scene& scene, ecs::EntityId entity, std::string_view name, f32 fallback)
    {
        auto readFrom = [&](const SkinnedMeshComponent& sk, f32& out) -> bool {
            if (sk.animRuntime.ptr && sk.animRuntime.ptr->graphPlayer.graph)
            {
                const u32 idx = sk.animRuntime.ptr->graphPlayer.graph->findParam(name);
                if (idx != kInvalidIndex) { out = sk.animRuntime.ptr->graphPlayer.getParam(idx, fallback); return true; }
            }
            for (const auto& [k, v] : sk.pendingGraphParams) if (k == name) { out = v; return true; }
            return false;
        };
        f32 val = fallback;
        auto& reg = const_cast<Scene&>(scene).registry();
        if (const auto* sk = reg.tryGet<SkinnedMeshComponent>(entity); sk && readFrom(*sk, val)) return val;
        for (const ecs::EntityId c : scene.childrenOf(entity))
            if (const auto* sk = reg.tryGet<SkinnedMeshComponent>(c); sk && readFrom(*sk, val)) return val;
        return fallback;
    }

    std::string getEntityAnimState(const Scene& scene, ecs::EntityId entity, std::string_view layerName)
    {
        auto readFrom = [&](const SkinnedMeshComponent& sk) -> std::string {
            const AnimGraphPlayer* gp = inspectEntityAnimGraph(sk);
            if (!gp || !gp->graph) return {};
            const u32 li = layerName.empty() ? 0u : gp->graph->findLayer(layerName);
            if (li == kInvalidIndex) return {};
            return std::string(gp->currentStateName(li));
        };
        auto& reg = const_cast<Scene&>(scene).registry();
        if (const auto* sk = reg.tryGet<SkinnedMeshComponent>(entity))
            if (std::string s = readFrom(*sk); !s.empty()) return s;
        for (const ecs::EntityId c : scene.childrenOf(entity))
            if (const auto* sk = reg.tryGet<SkinnedMeshComponent>(c))
                if (std::string s = readFrom(*sk); !s.empty()) return s;
        return {};
    }

    AnimRuntimeHandle::AnimRuntimeHandle() noexcept = default;
    AnimRuntimeHandle::~AnimRuntimeHandle() noexcept = default;
    AnimRuntimeHandle::AnimRuntimeHandle(const AnimRuntimeHandle&) noexcept : ptr(nullptr) {}
    AnimRuntimeHandle& AnimRuntimeHandle::operator=(const AnimRuntimeHandle&) noexcept { ptr.reset(); return *this; }
    AnimRuntimeHandle::AnimRuntimeHandle(AnimRuntimeHandle&&) noexcept = default;
    AnimRuntimeHandle& AnimRuntimeHandle::operator=(AnimRuntimeHandle&&) noexcept = default;

    namespace
    {
        RootMotionDelta blendRootMotion(const RootMotionDelta& a, const RootMotionDelta& b, f32 alpha) noexcept
        {
            if (!a.valid && !b.valid) return {};
            const Vec3 ta = a.valid ? a.translation : Vec3{};
            const Vec3 tb = b.valid ? b.translation : Vec3{};
            const Quat ra = a.valid ? a.rotation : Quat::identity();
            const Quat rb = b.valid ? b.rotation : Quat::identity();
            RootMotionDelta out{};
            out.translation = Vec3::lerp(ta, tb, alpha);
            out.rotation    = Quat::slerp(ra, rb, alpha);
            out.valid       = true;
            return out;
        }

        f32 yawFromQuat(const Quat& q) noexcept
        {
            const Vec3 f = q.rotate({ 0.0f, 0.0f, 1.0f });
            return std::atan2(f.x, f.z);
        }

        Quat quatFromTo(const Vec3& fromDir, const Vec3& toDir)
        {
            const Vec3 a = fromDir.normalized(), b = toDir.normalized();
            const f32 d = std::clamp(Vec3::dot(a, b), -1.0f, 1.0f);
            if (d < -0.99999f)
            {
                Vec3 ortho = Vec3::cross(Vec3{ 1, 0, 0 }, a);
                if (ortho.lengthSq() < 1e-4f) ortho = Vec3::cross(Vec3{ 0, 0, 1 }, a);
                return Quat::fromAxisAngle(ortho.normalized(), kPi);
            }
            const Vec3 c = Vec3::cross(a, b);
            return Quat{ c.x, c.y, c.z, 1.0f + d }.normalized();
        }

        // Extracts world rotation of a bone from its model matrix (removes scale).
        Quat extractRotation(const Mat4& m)
        {
            DirectX::XMVECTOR s, r, t;
            if (DirectX::XMMatrixDecompose(&s, &r, &t, m.toXM())) return Quat(r).normalized();
            return Quat::identity();
        }

        // Appends a segmented box/limb to a skinned mesh with smooth weight blending across parent/child bones.
        void addSkinnedLimb(MeshData& m, const Vec3& basePos, const Vec3& halfSize, u32 boneA, u32 boneB, f32 blendBottom = 0.2f)
        {
            constexpr u32 segs = 4;
            const Vec3 normals[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
            for (u32 s = 0; s < segs; ++s)
            {
                const f32 y0 = -halfSize.y + (2.0f * halfSize.y * s) / segs;
                const f32 y1 = -halfSize.y + (2.0f * halfSize.y * (s + 1)) / segs;
                const f32 yc = (y0 + y1) * 0.5f;
                const f32 hh = (y1 - y0) * 0.5f;
                const f32 tSeg = static_cast<f32>(s) / static_cast<f32>(segs);
                const f32 wB = (boneA == boneB) ? 0.0f : std::clamp((tSeg - (1.0f - blendBottom)) / (std::max)(blendBottom, 0.01f), 0.0f, 1.0f);
                const f32 wA = 1.0f - wB;

                for (const Vec3& n : normals)
                {
                    if (s > 0 && n.y < -0.5f) continue;
                    if (s + 1 < segs && n.y > 0.5f) continue;
                    const Vec3 up = std::fabs(n.y) > 0.5f ? Vec3(0, 0, 1) : Vec3(0, 1, 0);
                    const Vec3 u = Vec3::cross(up, n), v = Vec3::cross(n, u);
                    const u32 base = static_cast<u32>(m.vertices.size());
                    const f32 c[4][2] = { { -1, -1 }, { -1, 1 }, { 1, 1 }, { 1, -1 } };
                    for (const auto& k : c)
                    {
                        const Vec3 p = (n + u * k[0] + v * k[1]);
                        Vertex vx{};
                        vx.position = basePos + Vec3{ p.x * halfSize.x, yc + p.y * hh, p.z * halfSize.z };
                        vx.normal   = n;
                        vx.uv       = { k[0] * 0.5f + 0.5f, 0.5f - k[1] * 0.5f };
                        m.vertices.push_back(vx);
                        SkinWeight sw{};
                        sw.joints[0]  = boneA;
                        sw.joints[1]  = boneB;
                        sw.weights[0] = wA;
                        sw.weights[1] = wB;
                        m.skinWeights.push_back(sw);
                    }
                    m.indices.insert(m.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
                }
            }
        }
    }

    void Pose::setRestPose(const SkeletonAsset& skel)
    {
        const usize n = skel.bones.size();
        positions.resize(n);
        rotations.resize(n);
        scales.resize(n);
        morphs.clear();
        curves.clear();
        for (usize i = 0; i < n; ++i)
        {
            positions[i] = skel.bones[i].restPosition;
            rotations[i] = skel.bones[i].restRotation;
            scales[i]    = skel.bones[i].restScale;
        }
    }

    void sampleClip(const SkeletonAsset& skel, const AnimClipAsset& clip, f32 time, Pose& outPose)
    {
        sampleClipFast(skel, clip, time, outPose, nullptr);
    }

    void blendPoses(const Pose& a, const Pose& b, f32 alpha, Pose& outPose)
    {
        alpha = std::clamp(alpha, 0.0f, 1.0f);
        const usize n = (std::min)(a.boneCount(), b.boneCount());
        auto blendPairs = [&](const std::vector<std::pair<u32, f32>>& pa,
                              const std::vector<std::pair<u32, f32>>& pb,
                              std::vector<std::pair<u32, f32>>& dst,
                              std::vector<std::pair<u32, f32>>& scratch) {
            scratch.clear();
            if (!pa.empty() || !pb.empty())
            {
                for (const auto& [hash, w] : pa) scratch.emplace_back(hash, w * (1.0f - alpha));
                for (const auto& [hash, w] : pb)
                {
                    bool found = false;
                    for (auto& x : scratch) if (x.first == hash) { x.second += w * alpha; found = true; break; }
                    if (!found) scratch.emplace_back(hash, w * alpha);
                }
            }
            dst.assign(scratch.begin(), scratch.end());
        };
        thread_local std::vector<std::pair<u32, f32>> scratchPairs;
        blendPairs(a.morphs, b.morphs, outPose.morphs, scratchPairs);
        blendPairs(a.curves, b.curves, outPose.curves, scratchPairs);
        outPose.positions.resize(n);
        outPose.rotations.resize(n);
        outPose.scales.resize(n);
        for (usize i = 0; i < n; ++i)
        {
            outPose.positions[i] = Vec3::lerp(a.positions[i], b.positions[i], alpha);
            outPose.rotations[i] = Quat::slerp(a.rotations[i], b.rotations[i], alpha);
            outPose.scales[i]    = Vec3::lerp(a.scales[i], b.scales[i], alpha);
        }
    }

    // =================================================================================
    // Blend Spaces (1D & 2D) — zero heap allocation in steady state, exact root motion
    // =================================================================================
    void BlendSpace1D::evaluate(const SkeletonAsset& skel, const AssetDatabase& assets,
                                f32 param, f32 normalizedPhase, Pose& outPose,
                                f32 prevNormalizedPhase, RootMotionDelta* outRootMotion,
                                AnimSampleCursor* cursorA, AnimSampleCursor* cursorB) const
    {
        if (outRootMotion) outRootMotion->reset();
        if (samples.empty()) { outPose.setRestPose(skel); return; }

        thread_local std::vector<BlendSample1D> sorted;
        sorted.assign(samples.begin(), samples.end());
        if (sorted.size() > 1)
            std::sort(sorted.begin(), sorted.end(), [](const BlendSample1D& a, const BlendSample1D& b) { return a.coord < b.coord; });

        auto evalSingle = [&](const AnimClipAsset* c, Pose& dst, AnimSampleCursor* cur, RootMotionDelta* rm) {
            if (!c) { dst.setRestPose(skel); return; }
            const f32 dur = (std::max)(c->duration, 1e-4f);
            const f32 curT = normalizedPhase * dur;
            sampleClipFast(skel, *c, curT, dst, cur);
            if (c->rootMotion)
            {
                if (rm && prevNormalizedPhase >= 0.0f)
                {
                    const f32 prevT = prevNormalizedPhase * dur;
                    const f32 endT  = (normalizedPhase < prevNormalizedPhase && c->looping) ? (normalizedPhase + 1.0f) * dur : curT;
                    *rm = extractRootMotion(skel, *c, prevT, endT, cur);
                }
                stripRootMotionFromPose(skel, *c, dst, cur);
            }
        };

        if (sorted.size() == 1 || param <= sorted.front().coord)
        {
            evalSingle(assets.animClip(sorted.front().clipId), outPose, cursorA, outRootMotion);
            return;
        }
        if (param >= sorted.back().coord)
        {
            evalSingle(assets.animClip(sorted.back().clipId), outPose, cursorA, outRootMotion);
            return;
        }

        for (usize i = 0; i + 1 < sorted.size(); ++i)
        {
            if (param >= sorted[i].coord && param <= sorted[i + 1].coord)
            {
                const f32 span = sorted[i + 1].coord - sorted[i].coord;
                const f32 alpha = span > 1e-5f ? (param - sorted[i].coord) / span : 0.0f;
                const AnimClipAsset* ca = assets.animClip(sorted[i].clipId);
                const AnimClipAsset* cb = assets.animClip(sorted[i + 1].clipId);
                thread_local Pose pa, pb;
                RootMotionDelta rmA{}, rmB{};
                evalSingle(ca, pa, cursorA, outRootMotion ? &rmA : nullptr);
                evalSingle(cb, pb, cursorB, outRootMotion ? &rmB : nullptr);
                blendPoses(pa, pb, alpha, outPose);
                if (outRootMotion) *outRootMotion = blendRootMotion(rmA, rmB, alpha);
                return;
            }
        }
        outPose.setRestPose(skel);
    }

    void BlendSpace2D::evaluate(const SkeletonAsset& skel, const AssetDatabase& assets,
                                Vec2 param, f32 normalizedPhase, Pose& outPose,
                                f32 prevNormalizedPhase, RootMotionDelta* outRootMotion) const
    {
        if (outRootMotion) outRootMotion->reset();
        if (samples.empty()) { outPose.setRestPose(skel); return; }

        struct Weighted { usize idx; f32 w; };
        thread_local std::vector<Weighted> ws;
        ws.clear();
        f32 totalW = 0.0f;

        auto evalSingle = [&](const AnimClipAsset* c, Pose& dst, RootMotionDelta* rm) {
            if (!c) { dst.setRestPose(skel); return; }
            const f32 dur = (std::max)(c->duration, 1e-4f);
            const f32 curT = normalizedPhase * dur;
            sampleClipFast(skel, *c, curT, dst, nullptr);
            if (c->rootMotion)
            {
                if (rm && prevNormalizedPhase >= 0.0f)
                {
                    const f32 prevT = prevNormalizedPhase * dur;
                    const f32 endT  = (normalizedPhase < prevNormalizedPhase && c->looping) ? (normalizedPhase + 1.0f) * dur : curT;
                    *rm = extractRootMotion(skel, *c, prevT, endT, nullptr);
                }
                stripRootMotionFromPose(skel, *c, dst, nullptr);
            }
        };

        for (usize i = 0; i < samples.size(); ++i)
        {
            const f32 d2 = (samples[i].coord - param).lengthSq();
            if (d2 < 1e-6f)
            {
                evalSingle(assets.animClip(samples[i].clipId), outPose, outRootMotion);
                return;
            }
            ws.push_back({ i, 1.0f / d2 });
        }
        std::sort(ws.begin(), ws.end(), [](const Weighted& a, const Weighted& b) { return a.w > b.w; });
        if (ws.size() > 3) ws.resize(3);
        for (const auto& x : ws) totalW += x.w;

        thread_local Pose accum, p;
        RootMotionDelta accumRm{};
        f32 accumW = 0.0f;
        for (const auto& x : ws)
        {
            const AnimClipAsset* c = assets.animClip(samples[x.idx].clipId);
            if (!c) continue;
            RootMotionDelta stepRm{};
            evalSingle(c, p, outRootMotion ? &stepRm : nullptr);
            const f32 nw = x.w / (std::max)(totalW, 1e-6f);
            if (accumW == 0.0f)
            {
                accum = p;
                accumRm = stepRm;
                accumW = nw;
            }
            else
            {
                accumW += nw;
                const f32 frac = nw / accumW;
                blendPoses(accum, p, frac, accum);
                if (outRootMotion) accumRm = blendRootMotion(accumRm, stepRm, frac);
            }
        }
        if (accumW > 0.0f)
        {
            outPose = accum;
            if (outRootMotion) *outRootMotion = accumRm;
        }
        else outPose.setRestPose(skel);
    }

    // =================================================================================
    // State Machine (AnimGraphInstance) — supports cross-fade & Bollo inertial blending
    // =================================================================================
    f32 AnimGraphInstance::getParam(const std::string& name, f32 def) const
    {
        const auto it = params.find(name);
        return it != params.end() ? it->second : def;
    }

    void AnimGraphInstance::update(f32 dt, const SkeletonAsset& skel, const AssetDatabase& assets,
                                   Pose& outPose, RootMotionDelta* outRootMotion)
    {
        if (outRootMotion) outRootMotion->reset();
        if (states.empty())
        {
            outPose.setRestPose(skel);
            return;
        }
        currentState = (std::min)(currentState, static_cast<u32>(states.size() - 1));
        const f32 prevCurrTime = stateTime;
        const f32 prevOldTime  = prevStateTime;
        stateTime += dt;
        if (inTransition)
        {
            prevStateTime += dt;
            transitionElapsed += dt;
            if (transitionElapsed >= transitionDuration) inTransition = false;
        }

        auto evalState = [&](u32 idx, f32 tPrev, f32 tCurr, Pose& dst,
                             AnimSampleCursor* cA, AnimSampleCursor* cB, RootMotionDelta* rm) {
            if (rm) rm->reset();
            const AnimState& st = states[idx];
            if (st.kind == AnimState::Kind::Clip)
            {
                if (const AnimClipAsset* c = assets.animClip(st.clipId))
                {
                    sampleClipFast(skel, *c, tCurr, dst, cA);
                    if (c->rootMotion)
                    {
                        if (rm && tPrev >= 0.0f) *rm = extractRootMotion(skel, *c, tPrev, tCurr, cA);
                        stripRootMotionFromPose(skel, *c, dst, cA);
                    }
                }
                else dst.setRestPose(skel);
            }
            else if (st.kind == AnimState::Kind::Blend1D)
            {
                const f32 p = getParam(st.blend1D.paramName, 0.0f);
                const f32 cycleFreq = 0.7f + std::clamp(p, 0.0f, 1.5f) * 1.1f;
                const f32 phCurr = std::fmod(std::fmod(tCurr * cycleFreq, 1.0f) + 1.0f, 1.0f);
                const f32 phPrev = tPrev >= 0.0f ? std::fmod(std::fmod(tPrev * cycleFreq, 1.0f) + 1.0f, 1.0f) : -1.0f;
                st.blend1D.evaluate(skel, assets, p, phCurr, dst, phPrev, rm, cA, cB);
            }
            else
            {
                const Vec2 p{ getParam(st.blend2D.paramX, 0.0f), getParam(st.blend2D.paramY, 0.0f) };
                const f32 phCurr = std::fmod(std::fmod(tCurr, 1.0f) + 1.0f, 1.0f);
                const f32 phPrev = tPrev >= 0.0f ? std::fmod(std::fmod(tPrev, 1.0f) + 1.0f, 1.0f) : -1.0f;
                st.blend2D.evaluate(skel, assets, p, phCurr, dst, phPrev, rm);
            }
        };

        // Check outgoing transitions from the current state.
        bool justTransitioned = false;
        for (const AnimTransition& tr : transitions)
        {
            if (tr.fromState != currentState || tr.toState >= states.size()) continue;
            const f32 v = getParam(tr.paramName, 0.0f);
            bool fire = false;
            switch (tr.op)
            {
                case CompareOp::Greater: fire = v > tr.threshold; break;
                case CompareOp::Less:    fire = v < tr.threshold; break;
                case CompareOp::Equal:   fire = std::abs(v - tr.threshold) < 1e-3f; break;
            }
            if (fire)
            {
                const f32 dur = (std::max)(tr.duration, 0.01f);
                const bool wantInertial = (tr.inertial || useInertialBlend) && inertialBlendingEnabled();
                if (wantInertial && hasLastOutput)
                {
                    // Bollo GDC 2018 inertialization: capture current output pose + velocity, jump straight to target state.
                    thread_local Pose targetNow, targetNext;
                    constexpr f32 kVelEps = 1.0f / 120.0f;
                    evalState(tr.toState, -1.0f, 0.0f, targetNow, &cursorA, &cursorB, nullptr);
                    evalState(tr.toState, -1.0f, kVelEps, targetNext, nullptr, nullptr, nullptr);
                    inertialState.start(lastOutputPose, prevOutputPose, lastDt, targetNow, targetNext, kVelEps, dur);
                    prevState          = currentState;
                    prevStateTime      = stateTime;
                    currentState       = tr.toState;
                    stateTime          = 0.0f;
                    transitionElapsed  = dur;
                    transitionDuration = dur;
                    inTransition       = false;
                }
                else
                {
                    inertialState.reset();
                    prevState          = currentState;
                    prevStateTime      = stateTime;
                    currentState       = tr.toState;
                    stateTime          = 0.0f;
                    transitionElapsed  = 0.0f;
                    transitionDuration = dur;
                    inTransition       = true;
                }
                justTransitioned = true;
                break;
            }
        }

        RootMotionDelta currRm{}, prevRm{};
        evalState(currentState, justTransitioned ? 0.0f : prevCurrTime, stateTime, outPose, &cursorA, &cursorB, outRootMotion ? &currRm : nullptr);
        if (inTransition && prevState < states.size())
        {
            thread_local Pose prevPose;
            evalState(prevState, justTransitioned ? prevStateTime : prevOldTime, prevStateTime, prevPose, &cursorPrevA, &cursorPrevB, outRootMotion ? &prevRm : nullptr);
            const f32 alpha = std::clamp(transitionElapsed / (std::max)(transitionDuration, 1e-4f), 0.0f, 1.0f);
            blendPoses(prevPose, outPose, alpha, outPose);
            if (outRootMotion) *outRootMotion = blendRootMotion(prevRm, currRm, alpha);
        }
        else if (outRootMotion)
        {
            *outRootMotion = currRm;
        }

        if (inertialState.active)
        {
            if (inertialBlendingEnabled()) inertialState.apply(dt, outPose);
            else inertialState.reset();
        }

        // Record output history for zero-jump inertialization on future transitions.
        if (hasLastOutput) prevOutputPose = lastOutputPose;
        else prevOutputPose = outPose;
        lastOutputPose = outPose;
        lastDt = dt;
        hasLastOutput = true;
    }

    // =================================================================================
    // Model Matrices & Skin Palette
    // =================================================================================
    Mat4 boneModelMatrix(const SkeletonAsset& skel, const Pose& pose, i32 bone)
    {
        const auto local = [&](i32 b) { const usize i = static_cast<usize>(b); return Mat4::trs(pose.positions[i], pose.rotations[i], pose.scales[i]); };
        if (bone < 0) return Mat4::identity();
        Mat4 m = local(bone);
        for (i32 p = skel.bones[static_cast<usize>(bone)].parentIndex; p >= 0; p = skel.bones[static_cast<usize>(p)].parentIndex) m = m * local(p);
        return m;
    }

    void computeModelMatrices(const SkeletonAsset& skel, const Pose& pose, std::vector<Mat4>& outModel)
    {
        const usize n = skel.bones.size();
        outModel.resize(n);
        for (usize i = 0; i < n; ++i)
        {
            const Mat4 local = Mat4::trs(pose.positions[i], pose.rotations[i], pose.scales[i]);
            const i32 parent = skel.bones[i].parentIndex;
            if (parent >= 0 && static_cast<usize>(parent) < i)
            {
                outModel[i] = local * outModel[static_cast<usize>(parent)];
            }
            else
            {
                outModel[i] = local;
            }
        }
    }

    void computeSkinPalette(const SkeletonAsset& skel, const Pose& pose, std::vector<Mat4>& outSkin)
    {
        std::vector<Mat4> model;
        computeModelMatrices(skel, pose, model);
        const usize n = skel.bones.size();
        outSkin.resize(n);
        for (usize i = 0; i < n; ++i)
        {
            // Row-vector convention: vertex * inverseBind * boneModel.
            outSkin[i] = skel.bones[i].inverseBindMatrix * model[i];
        }
    }

    // =================================================================================
    // Inverse Kinematics: Two-Bone Analytical IK & FABRIK Multi-Bone IK
    // =================================================================================
    bool solveLookAt(const SkeletonAsset& skel, Pose& pose, const Vec3& target, f32 weight)
    {
        weight = std::clamp(weight, 0.0f, 1.0f);
        const i32 head = skel.findBone("Head");
        if (head < 0 || weight <= 1e-4f) return false;
        std::vector<Mat4> model;
        // Turns a bone towards the target about the model's axes; what is out of range stays for the next one.
        const auto turn = [&](i32 bone, f32 share, f32 maxYaw, f32 maxPitch) {
            if (bone < 0) return;
            computeModelMatrices(skel, pose, model);
            const Quat now = extractRotation(model[static_cast<usize>(bone)]);
            // Where it looks: the way the rest pose faces (+z), turned like the bone since then.
            const Quat rest = extractRotation(skel.bones[static_cast<usize>(bone)].inverseBindMatrix.inverse());
            const Vec3 is = (now * rest.conjugate()).rotate({ 0, 0, 1 }), to = target - model[static_cast<usize>(bone)].getTranslation();
            if (to.lengthSq() < 1e-6f) return;
            const Vec3 want = to.normalized();
            f32 yaw = std::atan2(want.x, want.z) - std::atan2(is.x, is.z);
            yaw = std::remainder(yaw, kTwoPi);
            const f32 pitch = std::asin(std::clamp(want.y, -1.0f, 1.0f)) - std::asin(std::clamp(is.y, -1.0f, 1.0f));
            const f32 y = std::clamp(yaw * share, -maxYaw, maxYaw) * weight, p = std::clamp(pitch * share, -maxPitch, maxPitch) * weight;
            const Vec3 side = Vec3{ is.z, 0.0f, -is.x }.normalized();
            const Quat solved = (Quat::fromAxisAngle({ 0, 1, 0 }, y) * Quat::fromAxisAngle(side, -p) * now).normalized();
            const i32 parent = skel.bones[static_cast<usize>(bone)].parentIndex;
            const Quat above = parent >= 0 ? extractRotation(model[static_cast<usize>(parent)]) : Quat::identity();
            pose.rotations[static_cast<usize>(bone)] = (above.conjugate() * solved).normalized();
        };
        constexpr f32 kDeg = kPi / 180.0f;
        turn(skel.findBone("Chest"), 0.18f, 14.0f * kDeg, 6.0f * kDeg);
        turn(skel.findBone("Neck"), 0.35f, 28.0f * kDeg, 16.0f * kDeg);
        turn(head, 0.80f, 40.0f * kDeg, 26.0f * kDeg);
        for (const char* eye : { "EyeR", "EyeL", "RightEye", "LeftEye" }) turn(skel.findBone(eye), 1.0f, 32.0f * kDeg, 22.0f * kDeg);
        return true;
    }

    bool solveTwoBoneIK(const SkeletonAsset& skel, Pose& pose, i32 rootBone, i32 midBone, i32 tipBone,
                        const Vec3& targetModel, const Vec3& poleModel, f32 weight)
    {
        const i32 n = static_cast<i32>(skel.bones.size());
        if (rootBone < 0 || midBone < 0 || tipBone < 0 || rootBone >= n || midBone >= n || tipBone >= n) return false;
        weight = std::clamp(weight, 0.0f, 1.0f);
        if (weight <= 1e-4f) return false;

        const Vec3 pRoot = boneModelMatrix(skel, pose, rootBone).getTranslation();
        const Vec3 pMid  = boneModelMatrix(skel, pose, midBone).getTranslation();
        const Vec3 pTip  = boneModelMatrix(skel, pose, tipBone).getTranslation();

        const f32 lenA = (pMid - pRoot).length();
        const f32 lenB = (pTip - pMid).length();
        if (lenA < 1e-4f || lenB < 1e-4f) return false;

        const Vec3 toTarget = targetModel - pRoot;
        const f32 maxReach  = (lenA + lenB) * 0.999f;
        const f32 minReach  = std::abs(lenA - lenB) + 0.001f;
        const f32 dist      = std::clamp(toTarget.length(), minReach, maxReach);
        const Vec3 aimDir   = toTarget.lengthSq() > 1e-8f ? toTarget.normalized() : Vec3{ 0, 0, 1 };

        // Law of cosines for desired angle at root joint.
        const f32 cosRoot = std::clamp((lenA * lenA + dist * dist - lenB * lenB) / (2.0f * lenA * dist), -1.0f, 1.0f);
        const f32 sinRoot = std::sqrt((std::max)(0.0f, 1.0f - cosRoot * cosRoot));

        // Pole plane basis: bend mid joint toward `poleModel`.
        Vec3 poleVec = (poleModel - pRoot) - aimDir * Vec3::dot(poleModel - pRoot, aimDir);
        if (poleVec.lengthSq() < 1e-6f)
        {
            poleVec = Vec3::cross(aimDir, std::abs(aimDir.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 });
        }
        poleVec = poleVec.normalized();

        const Vec3 desiredMid = pRoot + aimDir * (lenA * cosRoot) + poleVec * (lenA * sinRoot);
        const Vec3 desiredTip = pRoot + aimDir * dist;

        // Rotate root bone so (pRoot -> pMid) aligns with (pRoot -> desiredMid).
        auto applyWorldDelta = [&](i32 boneIdx, const Quat& worldDelta) {
            const i32 parent = skel.bones[boneIdx].parentIndex;
            const Quat parentWorldRot = (parent >= 0) ? extractRotation(boneModelMatrix(skel, pose, parent)) : Quat::identity();
            const Quat curWorldRot    = extractRotation(boneModelMatrix(skel, pose, boneIdx));
            const Quat solvedWorldRot = (worldDelta * curWorldRot).normalized();
            const Quat solvedLocal    = (parentWorldRot.conjugate() * solvedWorldRot).normalized();
            pose.rotations[boneIdx]   = Quat::slerp(pose.rotations[boneIdx], solvedLocal, weight);
        };

        const Quat rootDelta = quatFromTo(pMid - pRoot, desiredMid - pRoot);
        applyWorldDelta(rootBone, rootDelta);

        // After rotating the root, align mid -> tip toward desiredTip.
        const Vec3 newMid = boneModelMatrix(skel, pose, midBone).getTranslation();
        const Vec3 newTip = boneModelMatrix(skel, pose, tipBone).getTranslation();
        const Quat midDelta = quatFromTo(newTip - newMid, desiredTip - newMid);
        applyWorldDelta(midBone, midDelta);
        return true;
    }

    bool solveFabrikIK(const SkeletonAsset& skel, Pose& pose, const std::vector<i32>& chain,
                       const Vec3& targetModel, f32 weight, u32 maxIterations, f32 tolerance)
    {
        if (chain.size() < 2) return false;
        weight = std::clamp(weight, 0.0f, 1.0f);
        if (weight <= 1e-4f) return false;

        std::vector<Mat4> model;
        computeModelMatrices(skel, pose, model);

        const usize k = chain.size();
        std::vector<Vec3> pos(k);
        std::vector<f32> lengths(k - 1);
        f32 totalLen = 0.0f;
        for (usize i = 0; i < k; ++i)
        {
            if (chain[i] < 0 || static_cast<usize>(chain[i]) >= skel.bones.size()) return false;
            pos[i] = model[chain[i]].getTranslation();
        }
        for (usize i = 0; i + 1 < k; ++i)
        {
            lengths[i] = (pos[i + 1] - pos[i]).length();
            totalLen += lengths[i];
        }
        if (totalLen < 1e-4f) return false;

        const Vec3 rootOrigin = pos[0];
        if ((targetModel - rootOrigin).length() >= totalLen)
        {
            const Vec3 dir = (targetModel - rootOrigin).normalized();
            for (usize i = 0; i + 1 < k; ++i) pos[i + 1] = pos[i] + dir * lengths[i];
        }
        else
        {
            for (u32 iter = 0; iter < maxIterations; ++iter)
            {
                if ((pos.back() - targetModel).length() <= tolerance) break;
                // Backward pass: pull tip to target
                pos.back() = targetModel;
                for (i32 i = static_cast<i32>(k) - 2; i >= 0; --i)
                {
                    const Vec3 dir = (pos[i] - pos[i + 1]).normalized();
                    pos[i] = pos[i + 1] + dir * lengths[i];
                }
                // Forward pass: pin root back to origin
                pos[0] = rootOrigin;
                for (usize i = 0; i + 1 < k; ++i)
                {
                    const Vec3 dir = (pos[i + 1] - pos[i]).normalized();
                    pos[i + 1] = pos[i] + dir * lengths[i];
                }
            }
        }

        // Convert solved joint positions back into local bone rotations along the chain.
        for (usize i = 0; i + 1 < k; ++i)
        {
            computeModelMatrices(skel, pose, model);
            const i32 bi = chain[i];
            const i32 ci = chain[i + 1];
            const Vec3 curDir = model[ci].getTranslation() - model[bi].getTranslation();
            const Vec3 dstDir = pos[i + 1] - pos[i];
            if (curDir.lengthSq() < 1e-8f || dstDir.lengthSq() < 1e-8f) continue;

            const Quat delta = quatFromTo(curDir, dstDir);
            const i32 parent = skel.bones[bi].parentIndex;
            const Quat parentRot = (parent >= 0) ? extractRotation(model[parent]) : Quat::identity();
            const Quat curRot    = extractRotation(model[bi]);
            const Quat solvedLoc = (parentRot.conjugate() * (delta * curRot)).normalized();
            pose.rotations[bi]   = Quat::slerp(pose.rotations[bi], solvedLoc, weight);
        }
        return true;
    }

    // =================================================================================
    // Built-in Skinned Character + Skeleton + Clips (Idle, Walk, Run, Wave)
    // =================================================================================
    BuiltinCharacterIds registerBuiltinCharacter(AssetDatabase& assets)
    {
        BuiltinCharacterIds ids{};
        // 12-bone articulated humanoid skeleton:
        // 0:Hips, 1:Spine, 2:Chest, 3:Head, 4:UpperArmL, 5:ForearmL,
        // 6:UpperArmR, 7:ForearmR, 8:ThighL, 9:ShinL, 10:ThighR, 11:ShinR
        SkeletonAsset skel{};
        skel.name = "Mannequin Skeleton";
        auto addBone = [&](const char* name, i32 parent, Vec3 localPos) {
            BoneInfo b{};
            b.name         = name;
            b.parentIndex  = parent;
            b.restPosition = localPos;
            b.restRotation = Quat::identity();
            b.restScale    = { 1, 1, 1 };
            skel.bones.push_back(b);
        };
        addBone("Hips",      -1, {  0.00f,  0.95f, 0.0f });
        addBone("Spine",      0, {  0.00f,  0.22f, 0.0f });
        addBone("Chest",      1, {  0.00f,  0.26f, 0.0f });
        addBone("Head",       2, {  0.00f,  0.24f, 0.0f });
        addBone("UpperArmL",  2, { -0.27f,  0.14f, 0.0f });
        addBone("ForearmL",   4, {  0.00f, -0.32f, 0.0f });
        addBone("UpperArmR",  2, {  0.27f,  0.14f, 0.0f });
        addBone("ForearmR",   6, {  0.00f, -0.32f, 0.0f });
        addBone("ThighL",     0, { -0.13f, -0.05f, 0.0f });
        addBone("ShinL",      8, {  0.00f, -0.44f, 0.0f });
        addBone("ThighR",     0, {  0.13f, -0.05f, 0.0f });
        addBone("ShinR",     10, {  0.00f, -0.44f, 0.0f });

        Pose restPose;
        restPose.setRestPose(skel);
        std::vector<Mat4> bindModel;
        computeModelMatrices(skel, restPose, bindModel);
        for (usize i = 0; i < skel.bones.size(); ++i)
        {
            skel.bones[i].inverseBindMatrix = bindModel[i].inverse();
        }
        ids.skeletonId = assets.addSkeleton("builtin://skeleton/mannequin", skel);

        // Skinned mannequin mesh built around rest bone positions
        MeshData mesh{};
        auto bonePos = [&](u32 i) { return bindModel[i].getTranslation(); };
        addSkinnedLimb(mesh, bonePos(0), { 0.19f, 0.11f, 0.12f }, 0, 1);                      // Pelvis
        addSkinnedLimb(mesh, bonePos(1) + Vec3{ 0, 0.11f, 0 }, { 0.17f, 0.14f, 0.11f }, 1, 2); // Spine
        addSkinnedLimb(mesh, bonePos(2) + Vec3{ 0, 0.10f, 0 }, { 0.21f, 0.14f, 0.13f }, 2, 2); // Chest
        addSkinnedLimb(mesh, bonePos(3) + Vec3{ 0, 0.12f, 0 }, { 0.11f, 0.13f, 0.12f }, 3, 3); // Head
        addSkinnedLimb(mesh, bonePos(4) + Vec3{ 0, -0.15f, 0 }, { 0.06f, 0.16f, 0.06f }, 4, 5); // UpperArmL
        addSkinnedLimb(mesh, bonePos(5) + Vec3{ 0, -0.15f, 0 }, { 0.05f, 0.16f, 0.05f }, 5, 5); // ForearmL
        addSkinnedLimb(mesh, bonePos(6) + Vec3{ 0, -0.15f, 0 }, { 0.06f, 0.16f, 0.06f }, 6, 7); // UpperArmR
        addSkinnedLimb(mesh, bonePos(7) + Vec3{ 0, -0.15f, 0 }, { 0.05f, 0.16f, 0.05f }, 7, 7); // ForearmR
        addSkinnedLimb(mesh, bonePos(8) + Vec3{ 0, -0.21f, 0 }, { 0.075f, 0.22f, 0.075f }, 8, 9); // ThighL
        addSkinnedLimb(mesh, bonePos(9) + Vec3{ 0, -0.22f, 0 }, { 0.06f, 0.22f, 0.065f }, 9, 9);  // ShinL
        addSkinnedLimb(mesh, bonePos(10) + Vec3{ 0, -0.21f, 0 }, { 0.075f, 0.22f, 0.075f }, 10, 11); // ThighR
        addSkinnedLimb(mesh, bonePos(11) + Vec3{ 0, -0.22f, 0 }, { 0.06f, 0.22f, 0.065f }, 11, 11);  // ShinR
        fixWindingToNormals(mesh);
        computeTangents(mesh);
        ids.meshId = assets.addMesh("builtin://mesh/mannequin", "Skinned Mannequin", std::move(mesh), false);

        // Helper to generate smooth cyclic clips
        auto makeCyclicClip = [&](const char* path, const char* name, f32 dur, auto fillTrack) -> u64 {
            AnimClipAsset clip{};
            clip.name     = name;
            clip.duration = dur;
            clip.looping  = true;
            constexpr u32 kKeys = 17;
            for (u32 b = 0; b < skel.bones.size(); ++b)
            {
                BoneTrack tr{};
                tr.boneIndex = static_cast<i32>(b);
                tr.boneName  = skel.bones[b].name;
                for (u32 k = 0; k < kKeys; ++k)
                {
                    const f32 phase = static_cast<f32>(k) / static_cast<f32>(kKeys - 1);
                    const f32 t = phase * dur;
                    Vec3 pos = skel.bones[b].restPosition;
                    Vec3 eulerDeg{ 0, 0, 0 };
                    fillTrack(b, phase, pos, eulerDeg);
                    tr.positions.push_back({ t, pos });
                    tr.rotations.push_back({ t, Quat::fromEulerDegrees(eulerDeg) });
                }
                clip.tracks.push_back(std::move(tr));
            }
            return assets.addAnimClip(path, std::move(clip));
        };

        ids.idleClip = makeCyclicClip("builtin://anim/idle", "Idle", 2.4f, [](u32 b, f32 ph, Vec3& pos, Vec3& rot) {
            const f32 s = std::sin(ph * kTwoPi);
            if (b == 0) pos.y += s * 0.015f;
            if (b == 1) rot.x = 2.0f + s * 1.5f;
            if (b == 3) rot.y = std::sin(ph * kTwoPi * 0.5f) * 8.0f;
            if (b == 4) rot.z = -6.0f - s * 2.0f;
            if (b == 6) rot.z =  6.0f + s * 2.0f;
        });

        ids.walkClip = makeCyclicClip("builtin://anim/walk", "Walk", 1.0f, [](u32 b, f32 ph, Vec3& pos, Vec3& rot) {
            const f32 s = std::sin(ph * kTwoPi);
            const f32 c = std::cos(ph * kTwoPi);
            if (b == 0) { pos.y += std::abs(s) * 0.045f; rot.y = s * 6.0f; }
            if (b == 1) { rot.x = 5.0f; rot.y = -s * 8.0f; }
            if (b == 4) rot.x = -s * 28.0f;
            if (b == 5) rot.x = -(std::max)(0.0f, s) * 20.0f - 8.0f;
            if (b == 6) rot.x =  s * 28.0f;
            if (b == 7) rot.x = -(std::max)(0.0f, -s) * 20.0f - 8.0f;
            if (b == 8) rot.x =  s * 32.0f;
            if (b == 9) rot.x = (std::max)(0.0f, -c) * 42.0f;
            if (b == 10) rot.x = -s * 32.0f;
            if (b == 11) rot.x = (std::max)(0.0f,  c) * 42.0f;
        });

        ids.runClip = makeCyclicClip("builtin://anim/run", "Run", 0.65f, [](u32 b, f32 ph, Vec3& pos, Vec3& rot) {
            const f32 s = std::sin(ph * kTwoPi);
            const f32 c = std::cos(ph * kTwoPi);
            if (b == 0) { pos.y += std::abs(s) * 0.08f - 0.03f; rot.y = s * 10.0f; }
            if (b == 1) { rot.x = 14.0f; rot.y = -s * 14.0f; }
            if (b == 4) rot.x = -s * 55.0f;
            if (b == 5) rot.x = -55.0f - (std::max)(0.0f, s) * 25.0f;
            if (b == 6) rot.x =  s * 55.0f;
            if (b == 7) rot.x = -55.0f - (std::max)(0.0f, -s) * 25.0f;
            if (b == 8) rot.x =  s * 58.0f;
            if (b == 9) rot.x = (std::max)(0.0f, -c) * 75.0f + 10.0f;
            if (b == 10) rot.x = -s * 58.0f;
            if (b == 11) rot.x = (std::max)(0.0f,  c) * 75.0f + 10.0f;
        });

        ids.waveClip = makeCyclicClip("builtin://anim/wave", "Wave", 1.2f, [](u32 b, f32 ph, Vec3&, Vec3& rot) {
            const f32 s = std::sin(ph * kTwoPi * 2.0f);
            if (b == 3) rot.z = s * 6.0f;
            if (b == 6) { rot.z = 135.0f; rot.x = -15.0f; }
            if (b == 7) { rot.z = 22.0f + s * 28.0f; }
        });

        return ids;
    }

    AnimGraphInstance createDefaultLocomotionGraph(const BuiltinCharacterIds& ids)
    {
        AnimGraphInstance g{};
        AnimState loco{};
        loco.name = "Locomotion";
        loco.kind = AnimState::Kind::Blend1D;
        loco.blend1D.name      = "SpeedBlend";
        loco.blend1D.paramName = "speed";
        loco.blend1D.samples   = { { 0.0f, ids.idleClip }, { 0.5f, ids.walkClip }, { 1.0f, ids.runClip } };
        g.states.push_back(std::move(loco));

        AnimState wave{};
        wave.name   = "Wave";
        wave.kind   = AnimState::Kind::Clip;
        wave.clipId = ids.waveClip;
        g.states.push_back(std::move(wave));

        g.transitions.push_back({ 0, 1, "wave", CompareOp::Greater, 0.5f, 0.25f });
        g.transitions.push_back({ 1, 0, "wave", CompareOp::Less,    0.5f, 0.25f });
        return g;
    }

    namespace
    {
        // T21.6: turns a bone in model space; what hangs on it follows.
        void turnInModel(const SkeletonAsset& skel, const std::vector<Mat4>& model, i32 bone, const Quat& by, Pose& pose)
        {
            const i32 parent = skel.bones[static_cast<usize>(bone)].parentIndex;
            const Quat above = parent >= 0 ? extractRotation(model[static_cast<usize>(parent)]) : Quat::identity();
            Quat& own = pose.rotations[static_cast<usize>(bone)];
            own = (above.conjugate() * by * above * own).normalized();
        }

        // T21.6: the blow of a hit: half of the turn at the bone, the rest at the two above it, so the body gives way as one.
        void applyJolt(const SkeletonAsset& skel, const AnimJolt& jolt, Pose& pose)
        {
            const f32 angle = jolt.angle.length();
            if (jolt.bone < 0 || static_cast<usize>(jolt.bone) >= skel.bones.size() || angle < 1e-4f) return;
            thread_local std::vector<Mat4> model;
            const Vec3 axis = jolt.angle / angle;
            i32 chain[3]{ jolt.bone, -1, -1 };
            for (i32 i = 1; i < 3; ++i) chain[i] = chain[i - 1] >= 0 ? skel.bones[static_cast<usize>(chain[i - 1])].parentIndex : -1;
            for (i32 i = 2; i >= 0; --i)
            {
                if (chain[i] < 0 || skel.bones[static_cast<usize>(chain[i])].parentIndex < 0) continue;  // never the hips: the feet would fly
                computeModelMatrices(skel, pose, model);
                turnInModel(skel, model, chain[i], Quat::fromAxisAngle(axis, angle * (i == 0 ? 0.5f : (i == 1 ? 0.3f : 0.2f))), pose);
            }
        }

        // T21.6: the second hand comes to what the first one holds, after everything else has moved them.
        void applyGrip(const SkeletonAsset& skel, const AnimGrip& g, Pose& pose)
        {
            const usize n = skel.bones.size();
            if (g.hand < 0 || g.holder < 0 || static_cast<usize>(g.hand) >= n || static_cast<usize>(g.holder) >= n || g.weight <= 0.0f) return;
            const i32 mid = skel.bones[static_cast<usize>(g.hand)].parentIndex, root = mid >= 0 ? skel.bones[static_cast<usize>(mid)].parentIndex : -1;
            if (root < 0) return;
            thread_local std::vector<Mat4> model;
            computeModelMatrices(skel, pose, model);
            const Mat4 holder = model[static_cast<usize>(g.holder)];
            const Vec3 shoulder = model[static_cast<usize>(root)].getTranslation(), elbow = model[static_cast<usize>(mid)].getTranslation();
            const f32 arm = (elbow - shoulder).length() + (model[static_cast<usize>(g.hand)].getTranslation() - elbow).length();
            const Vec3 point = holder.transformPoint(g.point), along = holder.transformVector(g.along).normalized();
            // Beyond its reach it lets go, over the next fifth of the length of the arm.
            const f32 weight = g.weight * std::clamp(1.0f - ((point - shoulder).length() / arm - 1.0f) * 5.0f, 0.0f, 1.0f);
            if (weight <= 0.0f) return;
            for (i32 round = 0; round < 2; ++round)  // where the wrist has to be depends on how the hand lies
            {
                const Vec3 palm = extractRotation(model[static_cast<usize>(g.hand)]).rotate(g.palm);
                solveTwoBoneIK(skel, pose, root, mid, g.hand, point - palm, shoulder + Vec3{ shoulder.x > 0.0f ? 0.5f : -0.5f, -0.6f, -0.25f }, round == 0 ? weight : 1.0f);
                computeModelMatrices(skel, pose, model);
                const Vec3 fist = extractRotation(model[static_cast<usize>(g.hand)]).rotate(g.axis).normalized();
                const f32 sign = Vec3::dot(fist, along) < 0.0f ? -1.0f : 1.0f;
                turnInModel(skel, model, g.hand, Quat::slerp(Quat::identity(), quatFromTo(fist, along * sign), weight), pose);
                if (weight < 1.0f) break;
                computeModelMatrices(skel, pose, model);
            }
        }
    }

    namespace
    {
        struct PoseWork
        {
            ecs::EntityId entity{ ecs::kNullEntity };
            SkinnedMeshComponent* sk{ nullptr };
            DynamicBonesComponent* db{ nullptr };
            const SkeletonAsset* skel{ nullptr };
            f32 step{ 0.0f };
            f32 prevTime{ 0.0f };
            const SkinnedMeshComponent* same{ nullptr };
            ecs::EntityId heroOwner{ ecs::kNullEntity };  // T22.4: its movement steers the graph
            const FeetComponent* feet{ nullptr };         // T26.4
            AimComponent* aim{ nullptr };
            ecs::EntityId owner{ ecs::kNullEntity };      // the character, when it has one of the two
            const world::FaceComponent* face{ nullptr };  // T26.7
            const MeshAsset* faceMesh{ nullptr };
            f32 dt{ 0.0f };                               // T26.12: s since its last pose
            f32 pace{ 0.0f };                             // s until its next one, 0 = the next frame
            bool shown{ true };
        };
        std::span<const PoseWork> g_posed;  // T23.4: only while updateSceneRagdolls runs

        void placeBones(SkinnedMeshComponent& sk, const SkeletonAsset& skel, const Pose& pose)
        {
            computeModelMatrices(skel, pose, sk.boneModelMatrices);
            const usize bn = sk.boneModelMatrices.size();
            sk.boneModelPositions.resize(bn);
            sk.skinMatrices.resize(bn);
            for (usize i = 0; i < bn; ++i)
            {
                sk.boneModelPositions[i] = sk.boneModelMatrices[i].getTranslation();
                sk.skinMatrices[i]       = skel.bones[i].inverseBindMatrix * sk.boneModelMatrices[i];
            }
            sk.poseRevision = (sk.poseRevision + 1) & ~SkinnedMeshComponent::kOnlyPose;
        }

        // T26.12
        void copyPose(const SkinnedMeshComponent& from, SkinnedMeshComponent& to)
        {
            to.morphs             = from.morphs;
            to.curves             = from.curves;
            to.skinMatrices       = from.skinMatrices;
            to.boneModelPositions = from.boneModelPositions;
            to.boneModelMatrices  = from.boneModelMatrices;
            to.poseRevision       = from.poseRevision & SkinnedMeshComponent::kOnlyPose ? from.poseRevision : (to.poseRevision + 1) & ~SkinnedMeshComponent::kOnlyPose;
        }
        void mixMatrices(const std::vector<Mat4>& a, const std::vector<Mat4>& b, f32 t, std::vector<Mat4>& out)
        {
            out.resize(b.size());
            const __m128 k = _mm_set1_ps(t);
            const f32* pa = &a[0].m._11; const f32* pb = &b[0].m._11; f32* po = &out[0].m._11;
            for (usize i = 0, n = b.size() * 16; i < n; i += 4)
            {
                const __m128 x = _mm_loadu_ps(pa + i);
                _mm_storeu_ps(po + i, _mm_add_ps(x, _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(pb + i), x), k)));
            }
        }
        // Between its last two poses, as far as time went
        void showBetween(SkinnedMeshComponent& sk, AnimRuntimeState::Between& b)
        {
            if (b.toSkin.empty()) return;
            const f32 t = b.span > 0.0f ? std::clamp(b.run / b.span, 0.0f, 1.0f) : 1.0f;
            const bool mix = t < 0.999f && b.fromSkin.size() == b.toSkin.size();
            mixMatrices(mix ? b.fromSkin : b.toSkin, b.toSkin, mix ? t : 1.0f, sk.skinMatrices);
            mixMatrices(mix ? b.fromBones : b.toBones, b.toBones, mix ? t : 1.0f, sk.boneModelMatrices);
            sk.boneModelPositions.resize(sk.boneModelMatrices.size());
            for (usize i = 0; i < sk.boneModelMatrices.size(); ++i) sk.boneModelPositions[i] = sk.boneModelMatrices[i].getTranslation();
            static std::atomic<u32> number{ 0 };
            sk.poseRevision = SkinnedMeshComponent::kOnlyPose | number.fetch_add(1, std::memory_order_relaxed);
        }
    }

    const Pose* evaluatedPose(const SkinnedMeshComponent& mesh)
    {
        for (const PoseWork& w : g_posed)
            if (w.sk == &mesh) { const SkinnedMeshComponent& by = w.same ? *w.same : mesh; return by.animRuntime.ptr ? &by.animRuntime.ptr->pose : nullptr; }
        return nullptr;
    }

    void writePose(Scene& scene, const AssetDatabase& assets, std::span<const ecs::EntityId> meshes, const SkeletonAsset& skel, const Pose& pose)
    {
        for (const ecs::EntityId e : meshes)
        {
            auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(e);
            const SkeletonAsset* own = sk ? assets.skeleton(sk->skeleton.id) : nullptr;
            if (!own) continue;
            const Pose* wear = &pose;
            static thread_local Pose longer;
            if (own != &skel)  // clothes with bones of their own after those of the body
            {
                const usize n = skel.bones.size();
                const Pose* had = evaluatedPose(*sk);
                if (!had || own->bones.size() < n || had->positions.size() < own->bones.size()) continue;
                bool fits = true;
                for (usize i = 0; i < n && fits; ++i) fits = own->bones[i].name == skel.bones[i].name;
                if (!fits) continue;
                longer = *had;
                std::copy_n(pose.positions.begin(), n, longer.positions.begin());
                std::copy_n(pose.rotations.begin(), n, longer.rotations.begin());
                std::copy_n(pose.scales.begin(), n, longer.scales.begin());
                wear = &longer;
            }
            placeBones(*sk, *own, *wear);
            if (dynamicBonesEnabled()) if (auto* db = scene.registry().tryGet<DynamicBonesComponent>(e); db && db->enabled) saveAnimatedPoseForDynamicBones(*db, *wear);
        }
    }

    // ---- T26.4: Anim/BodyPlacement.h in the scene ----
    namespace
    {
        // How a mesh is turned inside its character: imported ones often look the other way.
        Quat turnInside(world::Scene& scene, ecs::EntityId mesh, ecs::EntityId character)
        {
            Quat q = Quat::identity();
            for (ecs::EntityId e = mesh; e != character && scene.isValid(e); e = scene.parentOf(e)) q = scene.registry().get<TransformComponent>(e).rotation * q;
            return q;
        }

        // T26.11: where a body is wanted: by its Character Controller, or, when something else moves it, on along its way.
        MatchWish wishOf(world::Scene& scene, ecs::EntityId mesh, ecs::EntityId character, f32 dt, AnimRuntimeState& rt)
        {
            MatchWish wish{};
            const ecs::EntityId body = scene.isValid(character) ? character : mesh;
            const TransformComponent& tr = scene.registry().get<TransformComponent>(body);
            const Quat back = (tr.rotation * turnInside(scene, mesh, body)).conjugate();
            auto* cc = scene.registry().tryGet<CharacterControllerComponent>(body);
            if (dt > 0.0f)
            {
                const ecs::EntityId on = cc && scene.isValid(cc->ground) ? cc->ground : ecs::kNullEntity;  // a lift takes its feet along
                const DVec3 onAt = on != ecs::kNullEntity ? scene.registry().get<TransformComponent>(on).worldPosition : DVec3{};
                if (rt.seen)
                {
                    DVec3 way = tr.worldPosition - rt.seenAt;
                    if (on != ecs::kNullEntity && on == rt.seenOn) way = way - (onAt - rt.seenOnAt);
                    wish.went = rt.seenTurn.conjugate().rotate(way.toFloat());
                    const Vec3 ahead = (rt.seenTurn.conjugate() * back.conjugate()).rotate({ 0, 0, 1 });
                    wish.wentTurn = std::atan2(ahead.x, ahead.z);
                    wish.stands = wish.went.lengthSq() < 1.0f && (!cc || (cc->grounded && !cc->swimming && !cc->seated && cc->down <= 0.0f && cc->carried <= 0.0f));
                }
                rt.seenOn = on;
                rt.seenOnAt = onAt;
                rt.seenTurn = back.conjugate();
                const Vec3 speed = rt.seen ? (tr.worldPosition - rt.seenAt).toFloat() / dt : Vec3{};
                rt.seenSpeed = speed.lengthSq() < 400.0f ? rt.seenSpeed + (speed - rt.seenSpeed) * (1.0f - std::exp(-dt / 0.08f)) : Vec3{};  // faster: it was put somewhere else
                rt.seenAt = tr.worldPosition;
                rt.seen = true;
            }
            if (cc && cc->wishLeft > 0.0f)
            {
                cc->wishLeft -= dt;
                wish.speed = back.rotate(cc->wish);
                wish.now   = back.rotate({ cc->velocity.x, 0.0f, cc->velocity.z });
                wish.turn  = cc->wishTurn;
                wish.free  = (cc->grounded || cc->coyoteTimer > 0.0f) && !cc->swimming && cc->dashLeft <= 0.0f && cc->hold <= 0.0f;
                return wish;
            }
            const Vec3 speed = back.rotate(rt.seenSpeed);
            wish.speed = wish.now = { speed.x, 0.0f, speed.z };
            return wish;
        }
        u64 rigKey(const SkeletonAsset& skel, const std::vector<std::string>& names, const std::string& more = {})
        {
            u64 h = skel.id * 1099511628211ull + skel.bones.size() + 1;
            const auto mix = [&](const std::string& s) { for (const char c : s) h = (h ^ static_cast<u8>(c)) * 1099511628211ull; h = (h ^ 0x1F) * 1099511628211ull; };
            for (const std::string& s : names) mix(s);
            mix(more);
            return h;
        }
        // Where the entity is in this frame: its world matrix may still be the one of the last.
        void placeNow(const Scene& scene, ecs::EntityId entity, Mat4& turn, DVec3& at)
        {
            ecs::EntityId chain[32];
            u32 n = 0;
            for (ecs::EntityId e = entity; scene.isValid(e) && n < 32; e = scene.parentOf(e)) chain[n++] = e;
            turn = Mat4::identity();
            at   = {};
            while (n-- > 0)
            {
                const auto& t = scene.registry().get<TransformComponent>(chain[n]);
                at   = at + turn.transformVectorD(t.position);
                turn = t.local() * turn;
            }
            turn = turn.withTranslation({ 0, 0, 0 });
        }

        void placeOnGround(const Scene& scene, const PoseWork& w, f32 dt, AnimRuntimeState& rt, Pose& pose)
        {
            if (!w.feet) { rt.feet = {}; return; }
            const FeetComponent& c = *w.feet;
            if (const u64 key = rigKey(*w.skel, c.feet); rt.legsOf != key) { rt.legsOf = key; rt.legs = findLegs(*w.skel, c.feet); rt.feet = {}; }
            if (rt.legs.legs.empty()) return;
            Mat4 turn;
            DVec3 at{};
            placeNow(scene, w.entity, turn, at);
            const f32 size = (std::max)(turn.transformVector({ 0, 1, 0 }).length(), 1e-4f);
            if ((at - rt.feetAt).lengthSq() > 4.0) rt.feet.fresh = true;  // it was put somewhere else
            const auto* cc = scene.isValid(w.owner) ? scene.registry().tryGet<CharacterControllerComponent>(w.owner) : nullptr;
            DVec3 way = at - rt.feetAt;
            rt.feetAt = at;
            const ecs::EntityId on = cc && scene.isValid(cc->ground) ? cc->ground : ecs::kNullEntity;  // a lift takes its feet along
            const DVec3 onAt = on != ecs::kNullEntity ? scene.registry().get<TransformComponent>(on).worldPosition : DVec3{};
            if (on != ecs::kNullEntity && on == rt.feetOn) way = way - (onAt - rt.feetOnAt);
            rt.feetOn   = on;
            rt.feetOnAt = onAt;
            const bool stands = !cc || (cc->grounded && !cc->swimming && !cc->seated && cc->down <= 0.0f && cc->carried <= 0.0f);
            const FeetSettings s{ c.up / size, c.down / size, c.lean, c.tilt, stands ? c.weight : 0.0f };
            const Mat4 back = turn.inverse();
            const f32 reach = (std::max)(c.up, c.down);
            const ecs::EntityId own = scene.isValid(w.owner) ? w.owner : w.entity;
            placeFeet(*w.skel, rt.legs, s, [&](const Vec3& p, f32& h, Vec3& n) {
                f32 y = 0.0f;
                Vec3 m{};
                if (!groundBelow(scene, at + DVec3(turn.transformVector(p)), reach, own, y, m)) return false;
                h = (y - static_cast<f32>(at.y)) / size;
                n = back.transformVector(m).normalized();
                return true;
            }, dt, back.transformVector(way.toFloat()), rt.feet, pose);
        }

        void aimAt(const Scene& scene, const PoseWork& w, f32 dt, AnimRuntimeState& rt, Pose& pose)
        {
            const AimComponent& c = *w.aim;
            if (const u64 key = rigKey(*w.skel, c.bones, c.pointer); rt.aimOf != key) { rt.aimOf = key; rt.aimRig = findAim(*w.skel, c.bones, c.pointer); rt.aim = {}; }
            Mat4 turn;
            DVec3 at{};
            placeNow(scene, w.entity, turn, at);
            DVec3 target(c.point);
            if (const ecs::EntityId e = scene.findByUuid(c.at.uuid); c.at.uuid && scene.isValid(e))
            {
                const auto& t = scene.registry().get<TransformComponent>(e);
                target = t.worldPosition + DVec3(t.world.transformVector(c.point));
            }
            constexpr f32 kRad = kPi / 180.0f;
            const AimSettings s{ c.axis.lengthSq() > 1e-6f ? c.axis : Vec3{ 0, 0, 1 }, c.sideways * kRad, c.up * kRad, c.speed * kRad, c.weight };
            aimSpine(*w.skel, rt.aimRig, s, turn.inverse().transformVector((target - at).toFloat()), c.enabled && c.weight > 0.0f, dt, rt.aim, pose);
        }

        // A one-shot whose way is bent moves its character itself: nothing pulls it down or stops it on the way to its place.
        bool bendStep(Scene& scene, const AssetDatabase& assets, const PoseWork& w, f32 dt, std::vector<ecs::EntityId>& moved)
        {
            SkinnedMeshComponent& sk = *w.sk;
            const auto it = std::ranges::find_if(sk.layers, [](const AnimLayer& l) { return l.bent; });
            if (it == sk.layers.end() || w.step <= 0.0f || !scene.isValid(w.owner)) return false;
            AnimLayer& l = *it;
            const f32 a = (std::max)(l.before, 0.0f), t0 = (std::max)(a, l.bentFrom), t1 = (std::min)(l.time, l.bentTo);
            if (l.time <= l.bentFrom) return false;
            if (t0 >= l.bentTo - 1e-5f) { l.bent = false; return false; }
            if (std::ranges::find(moved, w.owner) != moved.end()) return true;
            const AnimClipAsset* clip = assets.animClip(l.clip);
            if (!clip) return false;
            moved.push_back(w.owner);
            RootMotionDelta now{}, rest{};
            if (clip->rootMotion) { now = extractRootMotion(*w.skel, *clip, t0, t1); rest = extractRootMotion(*w.skel, *clip, t0, l.bentTo); }
            const f32 share = std::clamp((t1 - t0) / (std::max)(l.bentTo - t0, 1e-5f), 0.0f, 1.0f);
            TransformComponent& tr = scene.transform(w.owner);
            const Vec3 left = (l.bentAt - tr.position).toFloat();
            const Quat faces = tr.rotation * turnInside(scene, w.entity, w.owner);
            tr.position += DVec3(bentStep(faces.rotate(now.translation), faces.rotate(rest.translation), left, share));
            f32 yaw = yawFromQuat(now.rotation);
            if (l.bentTurn)
            {
                const Vec3 ahead = tr.rotation.rotate({ 0, 0, 1 });
                yaw += (std::remainder(l.bentYaw - std::atan2(ahead.x, ahead.z), kTwoPi) - yawFromQuat(rest.rotation)) * share;
            }
            tr.rotation = (Quat::fromAxisAngle({ 0, 1, 0 }, yaw) * tr.rotation).normalized();
            if (auto* cc = scene.registry().tryGet<CharacterControllerComponent>(w.owner))
            {
                cc->yaw += yaw;
                cc->carried  = dt + 1.0f / 60.0f;  // until the next frame has come here
                cc->velocity = {};
            }
            if (t1 >= l.bentTo - 1e-5f)
            {
                l.bent = false;
                if (auto* cc = scene.registry().tryGet<CharacterControllerComponent>(w.owner)) cc->carried = 0.0f;
            }
            return true;
        }
    }

    const SkinnedMeshComponent& poseShown(const Scene& scene, const SkinnedMeshComponent& mesh)
    {
        if (mesh.poseFrom == ecs::kNullEntity || !scene.isValid(mesh.poseFrom)) return mesh;
        const auto* other = scene.registry().tryGet<SkinnedMeshComponent>(mesh.poseFrom);
        return other && !other->skinMatrices.empty() ? *other : mesh;
    }

    void updateSceneAnimations(Scene& scene, const AssetDatabase& assets, f32 dt, bool advanceTime,
                               JobSystem* jobs, bool inPlayMode, const DVec3* cameraPos,
                               const game::Facts* facts, std::span<const CrowdView> views)
    {
        const auto tStart = std::chrono::steady_clock::now();
        world::gripAttachments(scene, assets);  // T21.6
        gatherGoals(scene, assets, dt);         // T22.3
        updateSceneFaces(scene, assets, advanceTime ? dt : 0.0f, inPlayMode, jobs, cameraPos);  // T26.7
        const bool anyFaces = facesEnabled() && scene.registry().any<world::FaceComponent>();
        const u64 idleId = AssetDatabase::idFromPath("builtin://anim/idle");
        const u64 defaultMannequinGraphId = AssetDatabase::idFromPath(kMannequinLocomotionGraphPath);

        // Snapshot pose hooks once on the main thread before parallel evaluation (zero lock contention on workers).
        static thread_local std::vector<RegisteredPoseHook> preHooks;
        static thread_local std::vector<RegisteredPoseHook> postHooks;
        snapshotPoseHooks(preHooks, postHooks);
        const bool hasAnyHooks = !preHooks.empty() || !postHooks.empty();

        // T15.1: who needs a pose of its own, in order; then the poses, side by side; then the copies.
        using Work = PoseWork;
        static thread_local std::vector<Work> work;
        work.clear();
        static thread_local std::vector<ecs::EntityId> leaders;  // T26.12: by work, whose pose it is
        leaders.clear();
        const SkinnedMeshComponent* before = nullptr;  // T13.7: body, eyes, teeth and clothes of a character follow each other and share one pose
        ecs::EntityId beforeHero = ecs::kNullEntity;
        auto& reg = scene.registry();
        u32 evaluatedCount = 0;
        u32 copiedCount    = 0;

        auto resolveGraphExternalValues = [&](auto&& self, ecs::EntityId meshEnt, AnimGraphPlayer& gp) -> void {
            if (!gp.graph) return;
            const CompiledAnimGraph& g = *gp.graph;
            if (!g.propRefs.empty())
            {
                gp.propValues.resize(g.propRefs.size());
                const entity::ClassInstanceComponent* inst = reg.tryGet<entity::ClassInstanceComponent>(meshEnt);
                if (!inst || !inst->values.type())
                {
                    const ecs::EntityId root = entity::ClassLibrary::instanceRoot(scene, meshEnt);
                    if (scene.isValid(root)) inst = reg.tryGet<entity::ClassInstanceComponent>(root);
                }
                if (!inst || !inst->values.type())
                {
                    const ecs::EntityId ch = world::characterOf(scene, meshEnt);
                    if (scene.isValid(ch)) inst = reg.tryGet<entity::ClassInstanceComponent>(ch);
                }
                for (usize i = 0; i < g.propRefs.size(); ++i)
                {
                    CondVal cv{};
                    if (inst && inst->values.type())
                    {
                        if (const reflect::FieldInfo* fi = inst->values.type()->field(g.propRefs[i]))
                        {
                            const void* obj = inst->values.data();
                            switch (fi->type)
                            {
                                case reflect::FieldType::Bool:   cv = CondVal::fromBool(fi->ref<bool>(obj)); break;
                                case reflect::FieldType::Int:    cv = CondVal::fromNumber(static_cast<f32>(fi->ref<i32>(obj))); break;
                                case reflect::FieldType::UInt:   cv = CondVal::fromNumber(static_cast<f32>(fi->ref<u32>(obj))); break;
                                case reflect::FieldType::Float:  cv = CondVal::fromNumber(fi->ref<f32>(obj)); break;
                                case reflect::FieldType::Enum:   cv = CondVal::fromNumber(static_cast<f32>(fi->ref<i32>(obj))); break;
                                case reflect::FieldType::String: cv = CondVal::fromString(fi->ref<std::string>(obj)); break;
                                default: break;
                            }
                        }
                    }
                    gp.propValues[i] = cv;
                }
            }
            if (!g.factRefs.empty())
            {
                gp.factValues.resize(g.factRefs.size());
                for (usize i = 0; i < g.factRefs.size(); ++i)
                {
                    CondVal cv{};
                    if (facts)
                    {
                        if (const game::FactValue* fv = facts->find(g.factRefs[i]))
                        {
                            if (const auto* b = std::get_if<bool>(fv))        cv = CondVal::fromBool(*b);
                            else if (const auto* n = std::get_if<f64>(fv))    cv = CondVal::fromNumber(static_cast<f32>(*n));
                            else if (const auto* s = std::get_if<std::string>(fv)) cv = CondVal::fromString(*s);
                        }
                    }
                    gp.factValues[i] = cv;
                }
            }
            for (AnimGraphLayerRuntime& l : gp.layers)
                for (const auto& sub : l.subs) if (sub) self(self, meshEnt, *sub);
        };

        // ---- T26.12: who needs a new pose in this frame ----
        struct Pace { ecs::EntityId e{}; SkinnedMeshComponent* sk{ nullptr }; u32 member{ 0 }; };
        struct Parts { u32 first{ 0 }, count{ 0 }; bool alone{ false }; };  // of a member, in `paces`; alone: something about it is its own
        static thread_local std::vector<CrowdMember> members;
        static thread_local std::vector<Pace> paces;       // by mesh, in the order of the registry
        static thread_local std::vector<Parts> partsOf;
        static thread_local std::vector<ecs::EntityId> shownOnly, going;
        static thread_local std::vector<std::pair<SkinnedMeshComponent*, const SkinnedMeshComponent*>> followers;
        followers.clear();
        members.clear(); paces.clear(); partsOf.clear(); shownOnly.clear(); going.clear();
        const f32 frameDt = dt;
        const bool crowd = crowdSettings().enabled && inPlayMode && advanceTime && dt > 0.0f && !views.empty() && !hasAnyHooks;
        if (crowd)
        {
            static thread_local std::vector<std::pair<u32, u32>> memberOf;  // by entity: frame, member
            static u32 stamp = 0;
            ++stamp;
            ecs::EntityId last = ecs::kNullEntity;
            u32 at = 0;
            reg.each<SkinnedMeshComponent>([&](ecs::EntityId e, SkinnedMeshComponent& sk) {
                const ecs::EntityId whose = characterOf(scene, e);
                if (whose != last)
                {
                    last = whose;
                    if (whose.index >= memberOf.size()) memberOf.resize(whose.index + 256, { 0u, 0u });
                    if (memberOf[whose.index].first != stamp)
                    {
                        memberOf[whose.index] = { stamp, static_cast<u32>(members.size()) };
                        CrowdMember m;
                        m.position = reg.get<TransformComponent>(whose).worldPosition;
                        const auto* cc = reg.tryGet<CharacterControllerComponent>(whose);
                        const auto* body = reg.tryGet<RagdollComponent>(whose);
                        m.whole = (cc && (cc->enablePlayerInput || cc->down > 0.0f || cc->carried > 0.0f || cc->hold > 0.0f)) || (body && ragdollBusy(*body)) ||
                                  reg.has<HeroComponent>(whose) || reg.has<AimComponent>(whose);
                        members.push_back(m);
                        partsOf.push_back({ static_cast<u32>(paces.size()), 0, body != nullptr });
                    }
                    else partsOf[memberOf[whose.index].second].alone = true;  // its meshes lie apart
                    at = memberOf[whose.index].second;
                }
                CrowdMember& m = members[at];
                if (const auto* mr = reg.tryGet<MeshRendererComponent>(e))
                    if (const MeshAsset* mesh = assets.mesh(mr->mesh.id))
                    {
                        const TransformComponent& t = reg.get<TransformComponent>(e);
                        m.radius = (std::max)(m.radius, mesh->sphere.w * t.world.transformVector({ 0, 1, 0 }).length());
                        partsOf[at].alone |= !mesh->morphs.empty() || mr->shown != 0 || mr->garmentBody != 0;
                    }
                if (!m.whole)
                {
                    const DynamicBonesComponent* bones = dynamicBonesEnabled() ? reg.tryGet<DynamicBonesComponent>(e) : nullptr;
                    m.whole = sk.givenPose || sk.ikEnabled || !sk.goals.empty() || !sk.grips.empty() || sk.jolt.bone >= 0 || sk.hold > 0.0f || (bones && bones->enabled) ||
                              reg.has<AimComponent>(e) || !sk.pendingGraphStateJson.empty();
                    if (!m.whole && anyFaces) if (const auto* f = faceOf(scene, e); f && f->state.ptr && f->state.ptr->near_) m.whole = true;
                }
                paces.push_back({ e, &sk, at });
                ++partsOf[at].count;
            });
            const CrowdSettings& settings = crowdSettings();
            for (CrowdMember& m : members) measureCrowd(m, views);
            if (settings.shared > 0.0f)
            {
                reg.each<AttachToBoneComponent>([&](ecs::EntityId e, AttachToBoneComponent&) {
                    if (const ecs::EntityId whose = characterOf(scene, e); whose.index < memberOf.size() && memberOf[whose.index].first == stamp) partsOf[memberOf[whose.index].second].alone = true;
                });
                for (u32 i = 0; i < members.size(); ++i)
                {
                    CrowdMember& m = members[i];
                    const Parts& parts = partsOf[i];
                    // The speed is followed for all that might come to share soon
                    AnimRuntimeState* first = paces[parts.first].sk->animRuntime.ptr.get();
                    if (!first) continue;
                    AnimRuntimeState::Between& b = first->between;
                    const Vec3 way = (m.position - b.at).toFloat();
                    b.at = m.position;
                    if (const f32 now = std::sqrt(way.x * way.x + way.z * way.z) / frameDt; now < 20.0f) b.speed += (now - b.speed) * (1.0f - std::exp(-frameDt / 0.15f));
                    if (m.whole || parts.alone || m.pixels > settings.shared) { b.gait = -1; continue; }
                    constexpr f32 kGait = 0.4f;  // m/s
                    if (b.gait < 0 || std::abs(b.speed / kGait - static_cast<f32>(b.gait)) > 0.7f) b.gait = b.speed < 0.15f ? 0 : (std::max)(static_cast<i32>(std::lround(b.speed / kGait)), 1);
                    const ecs::EntityId whose = characterOf(scene, paces[parts.first].e);
                    u64 h = 1469598103934665603ull;
                    const auto mix = [&](u64 v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 31; };
                    mix(static_cast<u64>(b.gait));
                    mix((whose.index * 2654435761u) >> 30);  // four that are not in step
                    bool alike = true;
                    for (u32 k = 0; k < parts.count && alike; ++k)
                    {
                        const Pace& part = paces[parts.first + k];
                        const SkinnedMeshComponent& sk = *part.sk;
                        AnimRuntimeState* rt = sk.animRuntime.ptr.get();
                        const auto* mr = reg.tryGet<MeshRendererComponent>(part.e);
                        alike = rt && mr && sk.useAnimGraph && sk.playing && sk.layers.empty() && !sk.lookAtEnabled && sk.pendingGraphParams.empty() && !sk.skinMatrices.empty() &&
                                !reg.has<ClothComponent>(part.e) && !reg.has<FurComponent>(part.e) && !reg.has<MorphComponent>(part.e);
                        if (!alike) break;
                        mix(sk.skeleton.id); mix(sk.animGraph.id); mix(mr->mesh.id); mix(std::bit_cast<u32>(sk.playRate));
                        if (sk.poseOf != ecs::kNullEntity) continue;  // it has no player of its own
                        AnimGraphPlayer& player = rt->graphPlayer;
                        alike = player.graph && player.graphId == sk.animGraph.id && !player.led && player.layers.size() == 1 && player.graph->layers.size() == 1 && !player.layers[0].inTransition &&
                                player.layers[0].currentState < player.graph->states.size();
                        if (!alike) break;
                        const CompiledState& state = player.graph->states[player.layers[0].currentState];
                        alike = state.kind != AnimStateKind::SubGraph && (state.looping || state.kind == AnimStateKind::Match);
                        if (!player.graph->propRefs.empty() || !player.graph->factRefs.empty()) resolveGraphExternalValues(resolveGraphExternalValues, part.e, player);
                        // What its graph decides by. When that is new since its last own pose, it decides for itself first.
                        u64 inputs = 1469598103934665603ull;
                        const auto note = [&](u64 v) { inputs = (inputs ^ v) * 1099511628211ull; inputs ^= inputs >> 29; };
                        for (const f32 v : player.params) note(static_cast<u64>(std::lround(v * 4.0f)));
                        for (const auto* values : { &player.propValues, &player.factValues }) for (const CondVal& v : *values) { note(static_cast<u64>(std::lround(v.num * 4.0f))); note(v.strHash); }
                        alike &= inputs == rt->between.used;
                        rt->between.inputs = inputs;
                        mix(inputs); mix(player.layers[0].currentState);
                    }
                    m.alike = alike ? h | 1ull : 0ull;
                }
            }
            CrowdStats& stats = crowdStats();
            stats.stretch = planCrowd(members, dt, settings);
            stats.characters = static_cast<u32>(members.size());
            stats.slower = stats.posed = stats.shown = stats.shared = 0;
            for (const CrowdMember& m : members) { stats.slower += m.pose > 0.0f; stats.shared += m.follows >= 0; }
            ++stats.frames;
        }
        usize meshNumber = 0;
        u32 lastPosed = kInvalidIndex, lastShown = kInvalidIndex;

        reg.each<SkinnedMeshComponent>([&](ecs::EntityId e, SkinnedMeshComponent& sk) {
            Pace* const pace = crowd ? &paces[meshNumber++] : nullptr;
            const CrowdMember* const member = pace ? &members[pace->member] : nullptr;
            sk.firedEvents.clear();
            sk.stateEvents.clear();
            sk.rootMotionDeltaPos = {};
            sk.rootMotionDeltaRot = Quat::identity();
            const SkeletonAsset* skel = assets.skeleton(sk.skeleton.id);
            if (!skel || skel->bones.empty()) return;

            // T26.12: time goes on for everybody, poses are made when they are due. All parts of a character count the same time.
            f32 dt = frameDt, waits = 0.0f;
            bool shown = true;
            sk.poseStays = false;
            sk.raysEvery = 1;
            sk.lodNearer = 1.0f;
            if (!member) sk.poseFrom = ecs::kNullEntity;
            else if (member->follows >= 0)
            {
                const Pace& theirs = paces[partsOf[static_cast<u32>(member->follows)].first + static_cast<u32>(pace - paces.data()) - partsOf[pace->member].first];
                sk.poseFrom = theirs.e;
                followers.push_back({ &sk, theirs.sk });
                AnimRuntimeState::Between& b = sk.animRuntime.ptr->between;
                b.owed = (std::min)(b.owed + frameDt, 0.25f);
                b.next = -1.0f;
                b.left = 0.0f;
                return;
            }
            if (member)
            {
                if (sk.poseFrom != ecs::kNullEntity)  // on its own again, from what was seen last
                {
                    if (const SkinnedMeshComponent& last = poseShown(scene, sk); &last != &sk) copyPose(last, sk);
                    sk.poseFrom = ecs::kNullEntity;
                    AnimRuntimeState& rt = *sk.animRuntime.ptr;
                    rt.seen = false;
                    rt.between.next = 0.0f;
                }
                sk.lodNearer = member->nearer;
                sk.raysEvery = static_cast<u8>(std::clamp(member->rays / frameDt, 1.0f, 60.0f));
                if (!sk.animRuntime.ptr) sk.animRuntime.ptr = std::make_unique<AnimRuntimeState>();
                AnimRuntimeState::Between& b = sk.animRuntime.ptr->between;
                if (member->pose <= 0.0f) { b.span = 0.0f; b.next = -1.0f; }
                else
                {
                    const ecs::EntityId whose = characterOf(scene, e);
                    if (b.next < 0.0f) { b.next = member->pose * (static_cast<f32>(whose.index * 2654435761u >> 16) / 65536.0f); b.shown = member->show * (static_cast<f32>(whose.index * 1640531527u >> 16) / 65536.0f); }
                    b.next   = (std::min)(b.next, member->pose) - frameDt;
                    b.run   += frameDt;
                    b.shown += frameDt;
                    shown = b.shown >= member->show - 0.5f * frameDt || sk.skinMatrices.empty();
                    if (shown) b.shown = 0.0f;
                    sk.poseStays = member->show > 0.0f;
                    if (shown && lastShown != pace->member) { lastShown = pace->member; ++crowdStats().shown; }
                    if (b.next > 0.0f && !sk.skinMatrices.empty())
                    {
                        b.owed += frameDt;
                        if (b.left > 0.0f) going.push_back(e);
                        if (shown) shownOnly.push_back(e);
                        return;
                    }
                    b.next = member->pose + (std::max)(b.next, -frameDt);
                    waits  = member->pose;
                }
                if (lastPosed != pace->member) { lastPosed = pace->member; ++crowdStats().posed; if (waits <= 0.0f) ++crowdStats().shown; }
                dt += b.owed;
                b.owed = 0.0f;
            }

            DynamicBonesComponent* db = dynamicBonesEnabled() ? reg.tryGet<DynamicBonesComponent>(e) : nullptr;
            if (db && (!db->enabled || (!inPlayMode && !db->previewInEdit))) db = nullptr;

            const ecs::EntityId parent = scene.parentOf(e);
            const ecs::EntityId heroOwner = (scene.isValid(parent) && reg.has<HeroComponent>(parent)) ? parent : ecs::kNullEntity;

            const f32 prevTime = sk.animTime;
            f32 step = (advanceTime && sk.playing) ? dt * sk.playRate : 0.0f;
            if (sk.hold > 0.0f && advanceTime) { sk.hold -= dt; step = 0.0f; }  // T21.6: hit stop
            world::advanceLayers(sk, assets, step);
            sk.animTime += step;

            // T26.11: the parts of one character are matched once
            const auto matchesMotion = [&](const SkinnedMeshComponent& s) {
                const AnimGraphAsset* g = s.useAnimGraph && !s.givenPose && s.animGraph.isValid() ? assets.animGraph(s.animGraph.id) : nullptr;
                return g && g->compiled && g->compiled->matches && s.pendingGraphStateJson.empty();
            };
            const auto canShare = [&](const SkinnedMeshComponent& s, bool hasDb, ecs::EntityId hOwner) {
                return !hasDb && !hasAnyHooks && !s.ikEnabled &&
                       (s.givenPose || (!s.useAnimGraph && s.clip.isValid()) || (hOwner != ecs::kNullEntity && s.useAnimGraph) || matchesMotion(s));
            };
            // T26.4: on the mesh or on its character
            const ecs::EntityId whose = characterOf(scene, e);
            const FeetComponent* feet = nullptr;
            AimComponent* aim = nullptr;
            if (bodyPlacementEnabled())
            {
                if (heroOwner == ecs::kNullEntity && !(feet = reg.tryGet<FeetComponent>(e)) && scene.isValid(whose)) feet = reg.tryGet<FeetComponent>(whose);  // heroes have their own (T22.4)
                if (!(aim = reg.tryGet<AimComponent>(e)) && scene.isValid(whose)) aim = reg.tryGet<AimComponent>(whose);
                if (feet && !feet->enabled) feet = nullptr;
                if (feet && cameraPos && (scene.registry().get<TransformComponent>(e).worldPosition - *cameraPos).lengthSq() > f64{ feet->distance } * feet->distance) feet = nullptr;
            }
            const world::FaceComponent* face = nullptr;
            const MeshAsset* faceMesh = nullptr;
            if (anyFaces)
                if (face = faceOf(scene, e); face && (!face->state.ptr || !face->state.ptr->near_)) face = nullptr;
            if (face) if (const auto* mr = reg.tryGet<MeshRendererComponent>(e)) if (faceMesh = assets.mesh(mr->mesh.id); faceMesh && faceMesh->morphs.empty()) faceMesh = nullptr;
            const FeetComponent* const feetBefore = work.empty() ? nullptr : work.back().feet;
            const AimComponent* const aimBefore = work.empty() ? nullptr : work.back().aim;
            const SkinnedMeshComponent* same = before;
            const ecs::EntityId prevHero = beforeHero;
            work.push_back({ e, &sk, db, skel, step, prevTime, nullptr, heroOwner, feet, aim, whose, face, faceMesh, dt, waits, shown });
            sk.poseOf = ecs::kNullEntity;
            leaders.push_back(work.size() > 1 && work[work.size() - 2].same ? leaders.back() : e);
            const bool shareable = !face && canShare(sk, db != nullptr, heroOwner);
            before     = shareable ? &sk : nullptr;
            beforeHero = shareable ? heroOwner : ecs::kNullEntity;

            const bool matchesPrev = before && same &&
                same->skeleton.id == sk.skeleton.id && feetBefore == feet && aimBefore == aim &&
                same->useAnimGraph == sk.useAnimGraph &&
                same->animGraph.id == sk.animGraph.id &&
                same->clip.id == sk.clip.id &&
                same->givenPose == sk.givenPose &&
                same->lookAtEnabled == sk.lookAtEnabled &&
                same->layers == sk.layers &&
                same->grips == sk.grips &&
                same->goals == sk.goals &&
                same->jolt == sk.jolt &&
                (!sk.useAnimGraph ? (same->animTime == sk.animTime) : ((heroOwner != ecs::kNullEntity && heroOwner == prevHero) ||
                    (scene.isValid(whose) && whose == characterOf(scene, work[work.size() - 2].entity) && same->playing == sk.playing && same->playRate == sk.playRate && same->hold == sk.hold && matchesMotion(sk)))) &&
                (!sk.lookAtEnabled || (same->lookAtWeight == sk.lookAtWeight && (same->lookAtTarget - sk.lookAtTarget).lengthSq() == 0.0f));

            if (matchesPrev)
            {
                const Work* leader = &work[work.size() - 2];
                work.back().same = leader->same ? leader->same : leader->sk;
                sk.poseOf = leaders.back() = leader->same ? leaders[leaders.size() - 2] : leader->entity;
                ++copiedCount;
            }
            else
            {
                if (!sk.animRuntime.ptr) sk.animRuntime.ptr = std::make_unique<AnimRuntimeState>();
                AnimRuntimeState& rt = *sk.animRuntime.ptr;
                rt.between.used = rt.between.inputs;

                // Bind compiled animation graph + snapshot class properties & facts on the main thread (lock-free on workers).
                if (!sk.givenPose && sk.useAnimGraph)
                {
                    u64 gid = sk.animGraph.id;
                    if (gid == 0 && assets.animClip(idleId))
                    {
                        gid = assets.animGraph(defaultMannequinGraphId)
                            ? defaultMannequinGraphId
                            : ensureMannequinLocomotionGraph(const_cast<AssetDatabase&>(assets));
                    }
                    const AnimGraphAsset* ga = gid ? assets.animGraph(gid) : nullptr;
                    if (ga && ga->compiled)
                    {
                        if (rt.graphPlayer.graphId != ga->id || rt.graphPlayer.graphRevision != ga->revision)
                            rt.graphPlayer.bind(ga->id, ga->revision, ga->compiled);
                        if (!sk.pendingGraphStateJson.empty())
                        {
                            if (auto j = JsonValue::parse(sk.pendingGraphStateJson))
                                rt.graphPlayer.applySavedState(*j, assets);
                            sk.pendingGraphStateJson.clear();
                        }
                        if (!sk.pendingGraphParams.empty())
                        {
                            for (const auto& [k, v] : sk.pendingGraphParams)
                                (void)rt.graphPlayer.setParamByName(k, v);
                            sk.pendingGraphParams.clear();
                        }
                        if (sk.animGraph.id == 0 && gid == defaultMannequinGraphId)
                        {
                            // Backward compatibility for legacy scenes driving Mannequin via speedParam/directionParam/waveParam
                            rt.graphPlayer.setParam(0, sk.speedParam);
                            rt.graphPlayer.setParam(1, sk.directionParam);
                            rt.graphPlayer.setParam(2, sk.waveParam);
                        }
                        rt.graphPlayer.prepare(assets);
                        rt.graphPlayer.wish = wishOf(scene, e, whose, dt, rt);
                        resolveGraphExternalValues(resolveGraphExternalValues, e, rt.graphPlayer);
                    }
                    else
                    {
                        rt.graphPlayer.graph.reset();
                    }
                }
                ++evaluatedCount;
            }
        });

        // Fixed 10-stage character evaluation order (PoseStage, T22.1):
        //   1. ClipOrGraph   2. Layers (Stance/Layer)   3. OneShot (Action/OneShot)
        //   4. PrePoseHooks  5. LookAt                  6. IK
        //   7. GripsAndJolt  8. PostPoseHooks           9. DynamicBones (Phase 2)
        //  10. Attachments
        const std::span<const RegisteredPoseHook> pre = preHooks, post = postHooks;  // the workers have vectors of their own
        const u32 maskVersion = boneMaskVersion();
        const auto evaluate = [&](const Work& w) {
            SkinnedMeshComponent& sk  = *w.sk;
            const SkeletonAsset* skel = w.skel;
            const f32 step            = w.step;
            AnimRuntimeState& rt      = *sk.animRuntime.ptr;
            Pose& pose                = rt.pose;
            RootMotionDelta totalRm{};
            const f32 dt              = w.dt;  // T26.12: since its last pose
            if (w.pace > 0.0f) { rt.between.fromSkin.swap(sk.skinMatrices); rt.between.fromBones.swap(sk.boneModelMatrices); }  // what is shown now

            // ---- Stage 1: ClipOrGraph (givenPose, single clip, or CompiledAnimGraph) ----
            if (sk.givenPose && sk.givenPose->boneCount() > 0 && sk.givenPose->boneCount() <= skel->bones.size())  // T16.2 / T23.1
            {
                if (sk.givenPose->boneCount() == skel->bones.size()) pose = *sk.givenPose;
                else
                {
                    // Garment skeleton extending a base character skeleton: copy base bones and keep extra garment bones at rest.
                    pose.setRestPose(*skel);
                    const usize copyN = sk.givenPose->boneCount();
                    for (usize i = 0; i < copyN; ++i)
                    {
                        pose.positions[i] = sk.givenPose->positions[i];
                        pose.rotations[i] = sk.givenPose->rotations[i];
                        pose.scales[i]    = sk.givenPose->scales[i];
                    }
                    pose.morphs = sk.givenPose->morphs;
                    pose.curves = sk.givenPose->curves;
                }
            }
            else if (!sk.useAnimGraph && sk.clip.isValid())
            {
                if (const AnimClipAsset* c = assets.animClip(sk.clip.id))
                {
                    sampleClipFast(*skel, *c, sk.animTime, pose, &rt.mainCursor);
                    if (c->rootMotion)
                    {
                        if (step != 0.0f) totalRm = extractRootMotion(*skel, *c, w.prevTime, sk.animTime, &rt.mainCursor);
                        stripRootMotionFromPose(*skel, *c, pose, &rt.mainCursor);
                    }
                    // T16.3: collect AnimEvents crossed during this frame's time advance
                    if (step > 0.0f && !c->events.empty())
                    {
                        const f32 dur = (std::max)(c->duration, 1e-4f);
                        const auto wrapT = [&](f32 t) { return c->looping ? std::fmod(std::fmod(t, dur) + dur, dur) : std::clamp(t, 0.0f, dur); };
                        const f32 t0 = wrapT(w.prevTime);
                        const f32 t1 = wrapT(sk.animTime);
                        const bool wrapped = c->looping && (t1 < t0 || step >= dur);
                        for (const AnimEvent& ev : c->events)
                        {
                            const f32 et = std::clamp(ev.time, 0.0f, dur);
                            const bool crossed = wrapped ? (et > t0 || et <= t1) : (et > t0 && et <= t1);
                            if (crossed) sk.firedEvents.emplace_back(ev.name, ev.value);
                        }
                    }
                }
                else pose.setRestPose(*skel);
            }
            else if (rt.graphPlayer.graph)
            {
                rt.scratchStateEvents.clear();
                rt.graphPlayer.evaluate(step, *skel, assets, sk.inertialBlend, pose, &totalRm,
                                        &sk.firedEvents, &rt.scratchStateEvents, maskVersion);
                for (const AnimStateChangeEvent& ev : rt.scratchStateEvents)
                    sk.stateEvents.push_back({ ev.stateName, ev.layerName, ev.entered });
                if (!rt.graphPlayer.layers.empty())
                {
                    const AnimGraphLayerRuntime& l0 = rt.graphPlayer.layers[0];
                    sk.currentState       = l0.currentState;
                    sk.prevState          = l0.prevState;
                    sk.animTime           = l0.stateTime;
                    sk.prevStateTime      = l0.prevStateTime;
                    sk.transitionTime     = l0.transitionElapsed;
                    sk.transitionDuration = l0.transitionDuration;
                    sk.inTransition       = l0.inTransition;
                }
                if (w.heroOwner != ecs::kNullEntity)
                    world::applyHeroGrounding(scene, w.entity, *skel, step, pose);
            }
            else if (sk.clip.isValid())
            {
                if (const AnimClipAsset* c = assets.animClip(sk.clip.id))
                    sampleClipFast(*skel, *c, sk.animTime, pose, &rt.mainCursor);
                else pose.setRestPose(*skel);
            }
            else
            {
                pose.setRestPose(*skel);
            }

            // ---- Stages 2 & 3: Layers (Stance/Layer) then OneShot (Action/OneShot) ----
            if (!sk.layers.empty())
            {
                if (rt.layerCursors.size() < sk.layers.size()) rt.layerCursors.resize(sk.layers.size());
                if (rt.layerMasks.size() < sk.layers.size()) rt.layerMasks.resize(sk.layers.size());
                auto applyLayerRange = [&](bool wantOneShot) {
                    for (usize li = 0; li < sk.layers.size(); ++li)
                    {
                        const AnimLayer& l = sk.layers[li];
                        const bool isOneShot = (l.slot == AnimLayer::Action || l.slot == AnimLayer::OneShot);
                        if (isOneShot != wantOneShot) continue;
                        const AnimClipAsset* c = assets.animClip(l.clip);
                        if (!c || l.weight <= 0.0f) continue;

                        const f32 smoothW = l.weight * l.weight * (3.0f - 2.0f * l.weight);
                        const f32 effW    = smoothW * std::clamp(l.targetWeight, 0.0f, 1.0f);
                        if (effW <= 1e-6f) continue;

                        AnimSampleCursor& lCur = rt.layerCursors[li];
                        sampleClipFast(*skel, *c, l.time, rt.layerPose, &lCur);
                        if (c->rootMotion)
                        {
                            if (step > 0.0f && l.before >= 0.0f)
                            {
                                const RootMotionDelta lRm = extractRootMotion(*skel, *c, l.before, l.time, &lCur);
                                if (lRm.valid) totalRm = blendRootMotion(totalRm, lRm, effW);
                            }
                            stripRootMotionFromPose(*skel, *c, rt.layerPose, &lCur);
                        }

                        AnimRuntimeState::LayerMask& mask = rt.layerMasks[li];
                        if (mask.bone != l.bone || mask.skeleton != skel->id || mask.version != maskVersion || mask.name != l.maskName)
                        {
                            mask.name = l.maskName; mask.bone = l.bone; mask.skeleton = skel->id; mask.version = maskVersion;
                            resolveMaskWeights(*skel, l.maskName, l.bone, mask.weights);
                        }
                        if (l.blendMode == static_cast<u8>(LayerBlendMode::Additive))
                        {
                            if (l.referenceFromRest)
                            {
                                rt.refPose.setRestPose(*skel);
                            }
                            else
                            {
                                const AnimClipAsset* refClip = l.referenceClip ? assets.animClip(l.referenceClip) : c;
                                if (refClip) sampleClipFast(*skel, *refClip, l.referenceTime, rt.refPose, nullptr);
                                else rt.refPose.setRestPose(*skel);
                            }
                            applyAdditivePose(pose, rt.layerPose, rt.refPose, mask.weights, effW);
                        }
                        else
                        {
                            blendPoseMasked(pose, rt.layerPose, mask.weights, effW);
                        }

                        if (!l.leaving)
                            for (const AnimEvent& ev : c->events)
                                if (world::layerCrossed(l, *c, ev.time)) sk.firedEvents.emplace_back(ev.name, ev.value);
                    }
                };
                applyLayerRange(false);  // Stage 2: Layers & additive
                applyLayerRange(true);   // Stage 3: One-shot actions
            }

            // ---- Stage 4: Pre-pose hooks ----
            if (!pre.empty())
            {
                PoseHookContext hctx{ scene, w.entity, sk, *skel, step, pose };
                for (const RegisteredPoseHook& h : pre)
                    if (h.entity == ecs::kNullEntity || h.entity == w.entity) h.fn(hctx);
            }

            // ---- T26.4: feet on the ground, then the aim: both before hands and eyes, which go by the body ----
            if (w.feet || !rt.feet.fresh) placeOnGround(scene, w, dt, rt, pose);
            if (w.aim) aimAt(scene, w, dt, rt, pose);

            // ---- Stage 5: Look-at (T13.6) ----
            if (sk.lookAtEnabled) solveLookAt(*skel, pose, sk.lookAtTarget, sk.lookAtWeight);
            if (w.face)  // T26.7
            {
                const u64 key = rigKey(*skel, {}, w.face->names) ^ (w.faceMesh ? w.faceMesh->id * 31 + w.faceMesh->morphs.size() : 0);
                if (rt.faceOf != key)
                {
                    rt.faceOf = key;
                    rt.face   = findFace(*skel, w.face->names);
                    rt.faceShapes = w.faceMesh ? findShapes(*w.faceMesh, w.face->names) : std::vector<FaceShape>{};
                }
                applyFace(*skel, rt.face, *w.face->state.ptr, w.face->lively, !sk.lookAtEnabled, pose);
            }

            // ---- Stage 6: IK (Two-Bone analytical or multi-bone FABRIK) ----
            if (sk.ikEnabled && sk.ikWeight > 0.001f)
            {
                const i32 tip = skel->findBone(sk.ikTipBone);
                if (tip >= 0)
                {
                    if (sk.ikSolver == IkSolverType::TwoBone)
                    {
                        const i32 mid  = skel->bones[tip].parentIndex;
                        const i32 root = mid >= 0 ? skel->bones[mid].parentIndex : -1;
                        if (root >= 0 && mid >= 0)
                            solveTwoBoneIK(*skel, pose, root, mid, tip, sk.ikTarget, sk.ikPole, sk.ikWeight);
                    }
                    else
                    {
                        rt.ikChain.clear();
                        i32 cur = tip;
                        const u32 maxLen = std::clamp(sk.ikChainLength, 2u, 16u);
                        while (cur >= 0 && rt.ikChain.size() < maxLen)
                        {
                            rt.ikChain.push_back(cur);
                            cur = skel->bones[cur].parentIndex;
                        }
                        std::reverse(rt.ikChain.begin(), rt.ikChain.end());
                        solveFabrikIK(*skel, pose, rt.ikChain, sk.ikTarget, sk.ikWeight);
                    }
                }
            }

            if (!sk.goals.empty()) applyGoals(*skel, sk.goals, pose);  // T22.3

            // ---- Stage 7: Grips and jolt (T21.6) ----
            applyJolt(*skel, sk.jolt, pose);
            for (const AnimGrip& g : sk.grips) applyGrip(*skel, g, pose);

            // ---- Stage 8: Post-pose hooks ----
            if (!post.empty())
            {
                PoseHookContext hctx{ scene, w.entity, sk, *skel, step, pose };
                for (const RegisteredPoseHook& h : post)
                    if (h.entity == ecs::kNullEntity || h.entity == w.entity) h.fn(hctx);
            }

            sk.morphs.assign(pose.morphs.begin(), pose.morphs.end());
            if (w.face) for (const FaceShape& k : rt.faceShapes) if (const f32 v = w.face->state.ptr->moves[static_cast<usize>(k.move)] * k.weight; v > 1e-4f) sk.morphs.emplace_back(k.hash, v);
            sk.curves.assign(pose.curves.begin(), pose.curves.end());
            if (totalRm.valid)
            {
                sk.rootMotionDeltaPos = totalRm.translation;
                sk.rootMotionDeltaRot = totalRm.rotation;
            }
            if (w.db) saveAnimatedPoseForDynamicBones(*w.db, pose);

            // Compute model matrices & skinning palette in-place (zero allocation once sized).
            const u32 revision = sk.poseRevision;
            placeBones(sk, *skel, pose);
            if (w.pace > 0.0f)  // T26.12: the way there starts at what is shown
            {
                AnimRuntimeState::Between& b = rt.between;
                b.toSkin.swap(sk.skinMatrices);
                b.toBones.swap(sk.boneModelMatrices);
                b.span = w.pace;
                b.run  = frameDt;
                if (w.shown) showBetween(sk, b);
                else { sk.skinMatrices = b.fromSkin; sk.boneModelMatrices = b.fromBones; sk.poseRevision = revision; }
            }
        };

        const std::span<const Work> all = work;     // the workers have a `work` of their own
        const auto parallel = [&](usize chunk, auto&& body) {
            const auto range = [&](usize begin, usize end) { for (usize i = begin; i < end; ++i) body(all[i]); };
            if (jobs && all.size() > 3) jobs->parallelFor(all.size(), chunk, range, jobs->frameThreads()); else range(0, all.size());
        };
        const auto copyWork = [](const Work& w) {
            if (w.shown) copyPose(*w.same, *w.sk);
            w.sk->firedEvents = w.same->firedEvents;
        };
        if (!crowd)
        {
            parallel(1, [&](const Work& w) { if (!w.same) evaluate(w); });
            parallel(16, [&](const Work& w) { if (w.same) copyWork(w); });
        }
        else  // T26.12: character by character: its new pose or a little further on the way to it, then the copies
        {
            struct Group { u32 first, count; bool pose; };
            static thread_local std::vector<Group> groups;
            groups.clear();
            for (u32 i = 0; i < all.size(); ++i)
                if (all[i].same && !groups.empty()) ++groups.back().count; else groups.push_back({ i, 1, true });
            const usize poses = groups.size();
            for (u32 i = 0; i < shownOnly.size(); ++i)
            {
                const ecs::EntityId of = reg.get<SkinnedMeshComponent>(shownOnly[i]).poseOf;
                if (of != ecs::kNullEntity && groups.size() > poses && shownOnly[groups.back().first] == of) ++groups.back().count; else groups.push_back({ i, 1, false });
            }
            const std::span<const Group> every = groups;
            const std::span<const ecs::EntityId> only = shownOnly;
            const auto range = [&](usize begin, usize end) {
                for (usize i = begin; i < end; ++i)
                {
                    const Group& g = every[i];
                    if (g.pose)
                    {
                        evaluate(all[g.first]);
                        for (u32 k = 1; k < g.count; ++k) copyWork(all[g.first + k]);
                        continue;
                    }
                    auto& sk = reg.get<SkinnedMeshComponent>(only[g.first]);
                    if (sk.poseOf != ecs::kNullEntity) continue;  // whose pose it is did not come before it: below
                    showBetween(sk, sk.animRuntime.ptr->between);
                    for (u32 k = 1; k < g.count; ++k) copyPose(sk, reg.get<SkinnedMeshComponent>(only[g.first + k]));
                }
            };
            if (jobs && every.size() > 3) jobs->parallelFor(every.size(), 8, range, jobs->frameThreads()); else range(0, every.size());
            for (const Group& g : every)
                if (!g.pose)
                    if (auto& sk = reg.get<SkinnedMeshComponent>(only[g.first]); scene.isValid(sk.poseOf))
                        if (const auto* from = reg.tryGet<SkinnedMeshComponent>(sk.poseOf)) copyPose(*from, sk);
        }

        for (const auto& [sk, theirs] : followers) if (!theirs->firedEvents.empty()) sk->firedEvents = theirs->firedEvents;  // steps are heard of all

        // Apply extracted root motion on the main thread (once per owning character entity).
        static thread_local std::vector<ecs::EntityId> rmApplied;
        rmApplied.clear();
        const auto goRoot = [&](ecs::EntityId mesh, const Vec3& way, f32 yaw, f32 seconds, bool led) {
            if (way.lengthSq() < 1e-12f && std::abs(yaw) < 1e-7f) return;
            const ecs::EntityId target = world::characterOf(scene, mesh);
            if (!scene.isValid(target)) return;
            if (std::find(rmApplied.begin(), rmApplied.end(), target) != rmApplied.end()) return;
            rmApplied.push_back(target);

            TransformComponent& tr = scene.transform(target);
            const Vec3 worldMove = (tr.rotation * turnInside(scene, mesh, target)).rotate(way);
            if (auto* cc = reg.tryGet<CharacterControllerComponent>(target))
            {
                if (led && seconds > 0.0f)  // T26.11
                {
                    cc->velocity.x = worldMove.x / seconds;
                    cc->velocity.z = worldMove.z / seconds;
                }
                cc->rootMotionMove += worldMove;
                cc->rootMotionYaw  += yaw;
            }
            else
            {
                tr.position += DVec3(worldMove);
                if (std::abs(yaw) > 1e-7f)
                    tr.rotation = (tr.rotation * Quat::fromAxisAngle({ 0, 1, 0 }, yaw)).normalized();
            }
        };
        for (const Work& w : all)
        {
            if (w.face && w.sk->animRuntime.ptr)  // T26.7: where the head is, for the next frame
                if (const i32 head = w.sk->animRuntime.ptr->face.head; head >= 0 && static_cast<usize>(head) < w.sk->boneModelMatrices.size())
                {
                    FaceState& s = *w.face->state.ptr;
                    const FaceRig& rig = w.sk->animRuntime.ptr->face;
                    const TransformComponent& t = scene.registry().get<TransformComponent>(w.entity);
                    s.headAt = t.worldPosition + DVec3(t.world.transformVector(w.sk->boneModelMatrices[static_cast<usize>(head)].getTranslation() + Vec3{ 0, rig.unit * 1.5f, 0 }));
                    for (ecs::EntityId e = w.entity; scene.isValid(e); e = scene.parentOf(e))
                        if (scene.registry().tryGet<world::FaceComponent>(e) == w.face) { s.ahead = scene.registry().get<TransformComponent>(e).world.inverse().transformVector(t.world.transformVector(rig.ahead)); break; }
                    s.placed = true;
                }
            if (w.aim && !w.same) { w.aim->off = w.sk->animRuntime.ptr->aim.off * (180.0f / kPi); w.aim->inReach = w.sk->animRuntime.ptr->aim.inReach; }  // T26.4
            if (w.same || !inPlayMode) continue;  // T22.2: a scene that is only looked at stays as it was made
            const SkinnedMeshComponent& sk = *w.sk;
            if (bendStep(scene, assets, w, w.dt, rmApplied)) continue;  // T26.4
            const bool led = sk.useAnimGraph && !sk.givenPose && w.sk->animRuntime.ptr && w.sk->animRuntime.ptr->graphPlayer.graph && w.sk->animRuntime.ptr->graphPlayer.led;
            if (led)
                if (auto* cc = reg.tryGet<CharacterControllerComponent>(world::characterOf(scene, w.entity))) cc->led = 0.12f + w.pace;
            const f32 yaw = yawFromQuat(sk.rootMotionDeltaRot);
            if (w.pace > 0.0f)  // T26.12: gone evenly until the next pose
            {
                AnimRuntimeState::Between& b = w.sk->animRuntime.ptr->between;
                b.way  = sk.rootMotionDeltaPos * (w.pace / w.dt) + b.way;
                b.yaw += yaw * (w.pace / w.dt);
                b.left = w.pace;
                going.push_back(w.entity);
                continue;
            }
            goRoot(w.entity, sk.rootMotionDeltaPos, yaw, w.dt, led);
        }
        for (const ecs::EntityId e : going)
        {
            const SkinnedMeshComponent& sk = reg.get<SkinnedMeshComponent>(e);
            AnimRuntimeState::Between& b = sk.animRuntime.ptr->between;
            const f32 part = std::clamp(frameDt / (std::max)(b.left, 1e-4f), 0.0f, 1.0f);
            goRoot(e, b.way * part, b.yaw * part, frameDt, sk.animRuntime.ptr->graphPlayer.led);
            b.way  = b.way * (1.0f - part);
            b.yaw *= 1.0f - part;
            b.left = part >= 1.0f ? 0.0f : b.left - frameDt;
        }

        // ---- Bodies that were struck or are down (T23.4) ----
        g_posed = all;
        updateSceneRagdolls(scene, assets, advanceTime ? dt : 0.0f, inPlayMode, jobs);
        g_posed = {};

        // ---- Stage 9: Dynamic bones (T23.1, Phase 2 parallel pass) ----
        updateSceneDynamicBones(scene, assets, dt, advanceTime, inPlayMode, cameraPos, jobs);

        // ---- Stage 10: Attachments (T21.6) ----
        world::placeAttachments(scene, assets);
        if (inPlayMode) applyProperties(scene);  // T22.2

        if (crowd) { CrowdStats& s = crowdStats(); s.allPosed += s.posed; s.allShown += s.shown; s.allShared += s.shared; }
        const f64 elapsedMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - tStart).count();
        setLastAnimSystemStats({ evaluatedCount, copiedCount, elapsedMs });
    }
}
