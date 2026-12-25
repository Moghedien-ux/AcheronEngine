#include <Acheron/Anim/ControlRig.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>

namespace acheron::anim
{
    using content::SkeletonAsset;

    namespace
    {
        std::vector<Mat4> modelOf(const SkeletonAsset& s, const Pose& p) { std::vector<Mat4> m; computeModelMatrices(s, p, m); return m; }
        Quat turnOf(const Mat4& m) { return world::rotationOf(m); }
        i32 parentOf(const SkeletonAsset& s, i32 b) { return b >= 0 ? s.bones[static_cast<usize>(b)].parentIndex : -1; }
        void setModelTurn(const SkeletonAsset& s, const std::vector<Mat4>& model, Pose& pose, i32 bone, const Quat& turn)
        {
            const i32 p = parentOf(s, bone);
            pose.rotations[static_cast<usize>(bone)] = ((p >= 0 ? turnOf(model[static_cast<usize>(p)]).conjugate() : Quat::identity()) * turn).normalized();
        }
        Quat turnFromTo(const Vec3& from, const Vec3& to)
        {
            const Vec3 a = from.normalized(), b = to.normalized(), c = Vec3::cross(a, b);
            const f32 d = Vec3::dot(a, b);
            if (d < -0.9999f) return Quat::fromAxisAngle(Vec3::cross(a, std::abs(a.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized(), kPi);
            return Quat{ c.x, c.y, c.z, 1.0f + d }.normalized();
        }
        // From below `top` down to `bone`; empty when it does not hang on it.
        std::vector<i32> between(const SkeletonAsset& s, i32 top, i32 bone)
        {
            std::vector<i32> out;
            for (i32 b = bone; b >= 0; b = parentOf(s, b)) { if (b == top) { std::reverse(out.begin(), out.end()); return out; } out.push_back(b); }
            return {};
        }
        // Every joint gives a part of the way, those near the end first, until the end is there.
        void bendChain(const SkeletonAsset& s, Pose& pose, const std::vector<i32>& chain, const Vec3& to)
        {
            const usize end = static_cast<usize>(chain.back());
            for (i32 round = 0; round < 24; ++round)
            {
                for (usize i = chain.size() - 1; i-- > 0;)
                {
                    const std::vector<Mat4> m = modelOf(s, pose);
                    const usize b = static_cast<usize>(chain[i]);
                    const Vec3 at = m[b].getTranslation(), now = m[end].getTranslation() - at, want = to - at;
                    if ((m[end].getTranslation() - to).lengthSq() < 1e-7f) return;
                    if (now.lengthSq() < 1e-8f || want.lengthSq() < 1e-8f) continue;
                    setModelTurn(s, m, pose, chain[i], (Quat::slerp(Quat::identity(), turnFromTo(now, want), round < 20 ? 0.5f : 1.0f) * turnOf(m[b])).normalized());
                }
            }
        }
        Vec3 acrossLine(const Vec3& v, const Vec3& line) { return v - line * Vec3::dot(v, line); }
    }

    const Limbs::Limb& limbOf(const Limbs& l, i32 limb) { return limb < 2 ? l.arms[limb] : l.legs[limb - 2]; }

    std::vector<RigHandle> controlRig(const SkeletonAsset& skel, const Limbs& limbs, const content::RigAsset* rig)
    {
        std::vector<RigHandle> out;
        std::set<i32> taken;
        const auto add = [&](RigHandle h) { if (h.bone >= 0 && taken.insert(h.bone).second) out.push_back(std::move(h)); };
        add({ HandleKind::Hips, limbs.hips, {}, -1 });
        for (i32 k = 0; k < 4; ++k)
            if (const Limbs::Limb& l = limbOf(limbs, k); l.whole()) { add({ HandleKind::Limb, l.end, {}, k }); add({ HandleKind::Bend, l.middle, {}, k }); }
        if (rig)
            for (const auto& c : rig->chains)
            {
                const i32 bone = skel.findBone(c.bone);
                if (bone < 0) continue;
                std::vector<i32> chain;
                for (i32 b = bone; b >= 0 && b != limbs.hips && parentOf(skel, b) >= 0 && chain.size() < c.length; b = parentOf(skel, b)) chain.insert(chain.begin(), b);
                if (chain.size() > 1) add({ HandleKind::Chain, bone, std::move(chain), -1 });
            }
        // The chest is where both arms begin; the head bends what is above it.
        i32 chest = -1;
        if (limbs.arms[0].whole() && limbs.arms[1].whole())
            for (i32 b = limbs.arms[0].upper; b >= 0 && chest < 0; b = parentOf(skel, b))
                for (i32 o = limbs.arms[1].upper; o >= 0; o = parentOf(skel, o)) if (o == b) { chest = b; break; }
        if (chest == limbs.hips) chest = -1;
        if (std::vector<i32> c = between(skel, limbs.hips, chest); c.size() > 1) add({ HandleKind::Chain, chest, std::move(c), -1 });
        if (std::vector<i32> c = between(skel, chest >= 0 ? chest : limbs.hips, limbs.head); c.size() > 1) add({ HandleKind::Chain, limbs.head, std::move(c), -1 });
        return out;
    }

    bool moveHandle(const SkeletonAsset& skel, const Limbs& limbs, const RigHandle& h, Pose& pose, const Vec3& to, bool feetStay)
    {
        if (h.kind == HandleKind::Hips || h.kind == HandleKind::Limb) return pullBone(skel, limbs, pose, h.bone, to, feetStay);
        if (h.kind == HandleKind::Chain)
        {
            if (h.chain.size() < 2) return pullBone(skel, limbs, pose, h.bone, to, feetStay);
            bendChain(skel, pose, h.chain, to);
            return true;
        }
        const Limbs::Limb& l = limbOf(limbs, h.limb);
        const std::vector<Mat4> m = modelOf(skel, pose);
        const Vec3 a = m[static_cast<usize>(l.upper)].getTranslation(), c = m[static_cast<usize>(l.end)].getTranslation();
        if (acrossLine(to - a, (c - a).normalized()).lengthSq() < 1e-6f) return true;  // on the line it can swing around: nowhere to point
        (void)solveTwoBoneIK(skel, pose, l.upper, l.middle, l.end, c, to, 1.0f);
        setModelTurn(skel, modelOf(skel, pose), pose, l.end, turnOf(m[static_cast<usize>(l.end)]));
        return true;
    }

    bool turnHandle(const SkeletonAsset& skel, const Limbs& limbs, const RigHandle& h, Pose& pose, const Quat& turn, bool feetStay)
    {
        if (h.kind != HandleKind::Chain || h.chain.size() < 2) { turnBone(skel, limbs, pose, h.bone, turn, feetStay); return true; }
        const Quat all = (turn * turnOf(modelOf(skel, pose)[static_cast<usize>(h.bone)]).conjugate()).normalized();
        const Quat part = Quat::slerp(Quat::identity(), all, 1.0f / static_cast<f32>(h.chain.size()));
        for (const i32 b : h.chain)
        {
            const std::vector<Mat4> m = modelOf(skel, pose);
            setModelTurn(skel, m, pose, b, (part * turnOf(m[static_cast<usize>(b)])).normalized());
        }
        return true;
    }

    // ---- in a game --------------------------------------------------------------------------------------------------------
    void gatherGoals(world::Scene& scene, const content::AssetDatabase& assets, f32 dt)
    {
        using namespace world;
        auto& reg = scene.registry();
        static thread_local std::vector<EntityId> had;  // only meshes that had one are looked at
        for (const EntityId e : had) if (scene.isValid(e)) if (auto* s = reg.tryGet<SkinnedMeshComponent>(e)) s->goals.clear();
        had.clear();
        static thread_local std::unordered_map<u64, std::pair<usize, Limbs>> known;  // by skeleton; the bones are counted in case it was imported again
        reg.each<HandleGoalComponent>([&](EntityId e, HandleGoalComponent& c) {
            const f32 wanted = c.enabled ? std::clamp(c.weight, 0.0f, 1.0f) : 0.0f, step = c.blend > 1e-3f ? dt / c.blend : 1.0f;
            c.now += std::clamp(wanted - c.now, -step, step);
            if (c.now <= 1e-4f) return;
            const EntityId named = scene.find(c.character);
            const EntityId who = characterOf(scene, scene.isValid(named) ? named : e);
            if (!scene.isValid(who)) return;
            static thread_local std::vector<EntityId> todo;
            todo.assign(1, who);
            bool made = false;
            AnimGoal g;
            u64 skeleton = 0;
            for (usize i = 0; i < todo.size(); ++i)
            {
                const EntityId mesh = todo[i];
                for (const EntityId child : scene.childrenOf(mesh)) if (!reg.has<AttachToBoneComponent>(child)) todo.push_back(child);
                auto* s = reg.tryGet<SkinnedMeshComponent>(mesh);
                if (!s || (made && s->skeleton.id != skeleton)) continue;
                if (!made)
                {
                    const SkeletonAsset* skel = assets.skeleton(s->skeleton.id);
                    if (!skel) continue;
                    auto& [bones, limbs] = known[skel->id];
                    if (bones != skel->bones.size()) { bones = skel->bones.size(); limbs = limbsOf(*skel); }
                    const i32 end = skel->findBone(c.handle);
                    for (i32 k = 0; k < 4; ++k)
                        if (const Limbs::Limb& l = limbOf(limbs, k); end >= 0 && l.end == end && l.whole()) { g.upper = l.upper; g.middle = l.middle; g.straight = k < 2 ? -limbs.facing : limbs.facing; }
                    g.end = end;
                    if (end < 0 || (g.upper < 0 && end != limbs.head))
                    {
                        if (!c.told) ACH_LOG_WARN("Anim", "Handle Goal of '{}': '{}' is no hand, foot or head of '{}'", scene.name(e), c.handle, scene.name(who));
                        c.told = true;
                        return;
                    }
                    // On something this character carries: its place belongs to the bone, which has not been moved yet in this frame.
                    Mat4 up = Mat4::identity();
                    EntityId held = e;
                    for (; scene.isValid(held) && held != who && !reg.has<AttachToBoneComponent>(held); held = scene.parentOf(held)) up = up * scene.transform(held).local();
                    Mat4 at;
                    if (const auto* a = scene.isValid(held) && held != who && characterOf(scene, held) == who ? reg.tryGet<AttachToBoneComponent>(held) : nullptr)
                    {
                        const content::RigPlace place = content::findPlace(*skel, assets.rig(skel->id), a->bone);
                        g.holder = place.bone;
                        at = up * Mat4::trs(a->offset, Quat::fromEulerDegrees(a->rotation), scene.transform(held).scale) * place.offset;
                    }
                    else at = scene.transform(e).world * scene.transform(mesh).world.inverse();
                    g.place  = at.getTranslation();
                    g.turn   = turnOf(at);
                    g.turned = c.turn;
                    g.weight = c.now;
                    skeleton = skel->id;
                    made = true;
                }
                s->goals.push_back(g);
                had.push_back(mesh);
            }
        });
    }

    void applyGoals(const SkeletonAsset& skel, std::span<const world::AnimGoal> goals, Pose& pose)
    {
        for (const bool carried : { false, true })  // what a hand holds is where that hand has gone
            for (const world::AnimGoal& a : goals)
            {
                if ((a.holder >= 0) != carried) continue;
                const Mat4 holder = boneModelMatrix(skel, pose, a.holder);  // -1: the model itself
                const Vec3 place = holder.transformPoint(a.place);
                if (a.upper < 0) { (void)solveLookAt(skel, pose, place, a.weight); continue; }
                LimbGoal g;
                g.limb     = { a.upper, a.middle, a.end };
                g.straight = a.straight;
                g.place    = place;
                g.turn     = a.turned ? (turnOf(holder) * a.turn).normalized() : turnOf(boneModelMatrix(skel, pose, a.end));
                g.weight   = a.weight;
                placeLimb(skel, pose, g);
            }
    }
}
