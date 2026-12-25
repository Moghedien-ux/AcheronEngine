// T26.4 (see BodyPlacement.h). Two-bone legs are solved exactly, longer ones with FABRIK (Aristidou and Lasenby 2011) from the pose they are
// in, so that every joint keeps bending its way. The rest is geometry.
#include <Acheron/Anim/BodyPlacement.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace acheron::anim
{
    using namespace content;
    using namespace world;

    namespace
    {
        f32 follow(f32 rate, f32 dt) noexcept { return dt <= 0.0f ? 1.0f : 1.0f - std::exp(-rate * dt); }
        f32 mix(f32 a, f32 b, f32 t) noexcept { return a + (b - a) * t; }
        f32 ramp(f32 a, f32 b, f32 x) noexcept { const f32 t = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }

        Quat between(const Vec3& a, const Vec3& b)
        {
            const Vec3 x = a.normalized(), y = b.normalized(), c = Vec3::cross(x, y);
            const f32 l = c.length(), d = Vec3::dot(x, y);
            if (l < 1e-6f) return d > 0.0f ? Quat::identity() : Quat::fromAxisAngle(std::abs(x.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }, kPi);
            return Quat::fromAxisAngle(c / l, std::atan2(l, d));
        }
        // Rotation of a bone in model space, by way of those above it: no scale gets in.
        Quat turnOf(const SkeletonAsset& skel, const Pose& pose, i32 bone)
        {
            Quat q = Quat::identity();
            for (i32 b = bone; b >= 0; b = skel.bones[static_cast<usize>(b)].parentIndex) q = pose.rotations[static_cast<usize>(b)] * q;
            return q.normalized();
        }
        void setTurn(const SkeletonAsset& skel, Pose& pose, i32 bone, const Quat& model)
        {
            const i32 above = skel.bones[static_cast<usize>(bone)].parentIndex;
            const Quat a = above >= 0 ? turnOf(skel, pose, above) : Quat::identity();
            pose.rotations[static_cast<usize>(bone)] = (a.conjugate() * model).normalized();
        }
        bool isAbove(const SkeletonAsset& skel, i32 upper, i32 bone)
        {
            for (i32 b = bone; b >= 0; b = skel.bones[static_cast<usize>(b)].parentIndex) if (b == upper) return true;
            return false;
        }
        i32 parentOf(const SkeletonAsset& skel, i32 b) { return skel.bones[static_cast<usize>(b)].parentIndex; }
    }

    namespace { std::atomic<bool> g_enabled{ true }; }
    void setBodyPlacementEnabled(bool enabled) noexcept { g_enabled.store(enabled, std::memory_order_relaxed); }
    bool bodyPlacementEnabled() noexcept { return g_enabled.load(std::memory_order_relaxed); }

    LegRig findLegs(const SkeletonAsset& skel, std::span<const std::string> names)
    {
        LegRig rig;
        const i32 n = static_cast<i32>(skel.bones.size());
        if (n < 2) return rig;
        Pose rest;
        rest.setRestPose(skel);
        std::vector<Mat4> model;
        computeModelMatrices(skel, rest, model);
        const auto at = [&](i32 b) { return model[static_cast<usize>(b)].getTranslation(); };
        f32 low = 1e9f, high = -1e9f;
        for (i32 b = 0; b < n; ++b) { low = (std::min)(low, at(b).y); high = (std::max)(high, at(b).y); }
        rig.height = high - low;
        if (rig.height < 1e-3f) return rig;
        const f32 H = rig.height;

        std::vector<i32> feet;
        for (const std::string& name : names) if (const i32 b = skel.findBone(name); b >= 0 && std::ranges::find(feet, b) == feet.end()) feet.push_back(b);
        if (names.empty())
        {
            std::vector<u8> hasChild(static_cast<usize>(n), 0);
            for (i32 b = 0; b < n; ++b) if (const i32 p = parentOf(skel, b); p >= 0) hasChild[static_cast<usize>(p)] = 1;
            for (i32 b = 0; b < n; ++b)
            {
                if (hasChild[static_cast<usize>(b)] || at(b).y > low + 0.10f * H) continue;
                // Up along toes and ball, as long as it stays near the ground.
                i32 foot = b;
                for (i32 p = parentOf(skel, foot); p >= 0 && at(p).y - at(foot).y < 0.10f * H && at(p).y < low + 0.16f * H; p = parentOf(skel, foot)) foot = p;
                // A leg stands under what it carries: a tail that hangs down ends somewhere else, but does not get there within three or four bones.
                i32 top = foot, count = 0;
                while (parentOf(skel, top) >= 0 && at(parentOf(skel, top)).y > at(top).y - 0.02f * H && count < 5 && at(top).y - at(foot).y < 0.30f * H) { top = parentOf(skel, top); ++count; }
                if (at(top).y - at(foot).y < 0.18f * H || count < 1) continue;
                if (std::ranges::find(feet, foot) == feet.end()) feet.push_back(foot);
            }
        }
        if (feet.empty()) return rig;

        // The bone they all hang on
        i32 body = parentOf(skel, feet[0]);
        while (body >= 0 && !std::ranges::all_of(feet, [&](i32 f) { return f != body && isAbove(skel, body, f); })) body = parentOf(skel, body);
        for (const i32 foot : feet)
        {
            Leg leg;
            leg.rest = at(foot);
            leg.bones.push_back(foot);
            for (i32 b = parentOf(skel, foot); b >= 0 && leg.bones.size() < 6; b = parentOf(skel, b))
            {
                if (std::ranges::any_of(feet, [&](i32 f) { return f != foot && isAbove(skel, b, f); })) break;  // it carries another leg too
                if (feet.size() == 1 && leg.bones.size() == 3) break;
                leg.bones.push_back(b);
            }
            // A hip bone that lies flat is not part of the leg: turning it would tear the pelvis.
            while (leg.bones.size() > 3 && at(leg.bones.back()).y - at(leg.bones[leg.bones.size() - 2]).y < 0.06f * H) leg.bones.pop_back();
            if (leg.bones.size() < 3) continue;  // without a knee nothing can bend: its last bone is the shin, not the foot
            std::ranges::reverse(leg.bones);
            for (usize i = 1; i < leg.bones.size(); ++i) leg.length += (at(leg.bones[i]) - at(leg.bones[i - 1])).length();
            for (i32 b = 0; b < n; ++b) if (const f32 z = at(b).z - leg.rest.z; b != foot && isAbove(skel, foot, b) && std::abs(z) > std::abs(leg.ahead)) leg.ahead = z;  // imported people look along -z
            rig.legs.push_back(std::move(leg));
        }
        if (body < 0 && !rig.legs.empty()) body = parentOf(skel, rig.legs[0].bones[0]);
        rig.body = body >= 0 ? body : 0;
        if (rig.legs.size() == 1) rig.body = (std::max)(parentOf(skel, rig.legs[0].bones[0]), 0);
        return rig;
    }

    void placeFeet(const SkeletonAsset& skel, const LegRig& rig, const FeetSettings& s, const GroundBelow& ground, f32 dt, const Vec3& way, FeetState& state, Pose& pose)
    {
        const usize n = rig.legs.size();
        if (n == 0 || rig.body < 0 || pose.boneCount() != skel.bones.size()) return;
        if (state.feet.size() != n) { state = {}; state.feet.resize(n); }
        if (state.fresh) dt = 0.0f;
        state.fresh = false;
        state.weight = mix(state.weight, std::clamp(s.weight, 0.0f, 1.0f), follow(10.0f, dt));
        if (state.weight < 1e-3f) { state.sink = state.pitch = state.roll = 0.0f; for (auto& f : state.feet) f = {}; return; }
        const f32 H = rig.height, W = state.weight;
        if (dt > 0.0f && std::abs(way.y) < s.up + s.down)
        {
            for (auto& f : state.feet) { f.ground -= way.y; f.held -= way.y; }
            state.sink -= way.y;
        }

        std::vector<Mat4> model;
        computeModelMatrices(skel, pose, model);
        const auto at = [&](i32 b) { return model[static_cast<usize>(b)].getTranslation(); };

        // ---- the ground below each foot, at its ankle and its toes: the higher one counts, so that a foot does not go into the next step ----
        std::vector<Vec3> goal(n);
        std::vector<Quat> was(n);
        for (usize k = 0; k < n; ++k)
        {
            const Leg& leg = rig.legs[k];
            FeetState::Foot& f = state.feet[k];
            const i32 foot = leg.bones.back();
            const Vec3 p = at(foot);
            was[k] = turnOf(skel, pose, foot);
            const f32 lift = (std::max)(p.y - leg.rest.y, 0.0f);
            const f32 stood = f.contact;
            f.contact = 1.0f - ramp(0.015f * H, 0.09f * H, lift);
            const Vec3 pace = dt > 0.0f ? Vec3{ p.x - f.last.x + way.x, 0.0f, p.z - f.last.z + way.z } / dt : Vec3{};
            f.speed = f.speed + (pace - f.speed) * follow(30.0f, dt);
            f.last  = p;
            f32 wanted = 0.0f;
            Vec3 normal{ 0, 1, 0 };
            bool any = false;
            for (const f32 ahead : { 0.0f, leg.ahead * 0.8f })
            {
                f32 h = 0.0f;
                Vec3 m{ 0, 1, 0 };
                if (ground({ p.x, 0.0f, p.z + ahead }, h, m) && h <= s.up && h >= -s.down)
                {
                    // On a slope the foot lies along it: only what is higher than that lifts it.
                    const f32 along = any && normal.y > 0.5f ? std::clamp(-normal.z / normal.y, -0.8f, 0.8f) * ahead * std::clamp(s.tilt, 0.0f, 1.0f) : 0.0f;
                    if (!any || h - along > wanted + 0.005f * H) { wanted = h - along; normal = any ? (normal + m).normalized() : m; any = true; }
                }
                if (std::abs(leg.ahead) < 0.01f * H) break;
            }
            // A foot that stands keeps its ground while it does not slide: on the rim of a step a millimetre would be a whole step.
            if (f.contact > 0.9f)
            {
                f.slid += pace * dt;
                if (!f.planted || dt <= 0.0f || f.slid.length() > 0.02f * H) { f.planted = true; f.slid = {}; f.held = wanted; f.heldNormal = normal; }
                else if (f.held > wanted) { wanted = f.held; normal = f.heldNormal; }
            }
            else f.planted = false;
            // A foot on its way goes for the ground where it will be in a moment.
            f32 soon = wanted, least = wanted;
            if (f.contact < 0.99f && f.speed.lengthSq() > 0.04f)
            {
                f32 h = 0.0f;
                Vec3 m{};
                const Vec3 there = p + f.speed * 0.08f;
                if (ground({ there.x, 0.0f, there.z }, h, m) && h <= s.up && h >= -s.down) soon = mix(h, wanted, f.contact);
                const Vec3 heel = p - f.speed.normalized() * (0.03f * H);  // not down before all of it has left the step
                if (ground({ heel.x, 0.0f, heel.z }, h, m) && h <= s.up && h >= -s.down && h > least) least = f.contact < stood ? h : mix(h, least, f.contact);
            }
            f.ground = mix(f.ground, soon, follow(mix(18.0f, 45.0f, f.contact), dt));
            f.ground = (std::max)(f.ground, least - lift);  // never below the ground
            f.normal = (f.normal + (normal - f.normal) * follow(14.0f, dt)).normalized();
            goal[k] = p + Vec3{ 0, f.ground * W, 0 };
        }

        // ---- the body: over the plane through the ground of its feet, or as low as the lowest one ----
        const Vec3 middle = at(rig.body);
        f32 sink = 1e9f, pitch = 0.0f, roll = 0.0f;
        for (const auto& f : state.feet) sink = (std::min)(sink, f.ground);
        if (n >= 3)
        {
            Vec3 mean{};
            for (usize k = 0; k < n; ++k) mean += Vec3{ goal[k].x, state.feet[k].ground, goal[k].z };
            mean = mean / static_cast<f32>(n);
            f32 xx = 0, zz = 0, xz = 0, xy = 0, zy = 0;
            for (usize k = 0; k < n; ++k)
            {
                const f32 x = goal[k].x - mean.x, z = goal[k].z - mean.z, y = state.feet[k].ground - mean.y;
                xx += x * x; zz += z * z; xz += x * z; xy += x * y; zy += z * y;
            }
            const f32 soft = 0.004f * H * H * static_cast<f32>(n);  // feet close together say little about the slope
            xx += soft; zz += soft;
            const f32 det = xx * zz - xz * xz, bx = (xy * zz - zy * xz) / det, bz = (zy * xx - xy * xz) / det;
            constexpr f32 kMost = 0.6f;
            const f32 lean = std::clamp(s.lean, 0.0f, 1.0f);
            pitch = std::clamp(-std::atan(bz) * lean, -kMost, kMost);
            roll  = std::clamp(std::atan(bx) * lean, -kMost, kMost);
            sink  = mix(sink, mean.y + bx * (middle.x - mean.x) + bz * (middle.z - mean.z), lean);
        }
        const f32 pace = follow(14.0f, dt);
        state.sink  = mix(state.sink, sink, pace);
        state.pitch = mix(state.pitch, pitch, follow(9.0f, dt));
        state.roll  = mix(state.roll, roll, follow(9.0f, dt));
        const Quat turn = (Quat::fromAxisAngle({ 0, 0, 1 }, state.roll * W) * Quat::fromAxisAngle({ 1, 0, 0 }, state.pitch * W)).normalized();
        f32 lower = 0.0f;  // no leg that stands is stretched too far
        for (usize k = 0; k < n; ++k)
        {
            const Leg& leg = rig.legs[k];
            const Vec3 hip = middle + turn.rotate(at(leg.bones[0]) - middle) + Vec3{ 0, state.sink * W, 0 }, d = goal[k] - hip;
            const f32 reach = (std::max)(leg.length * 0.992f, (at(leg.bones.back()) - at(leg.bones[0])).length()), flat = d.x * d.x + d.z * d.z;
            lower = (std::max)(lower, (hip.y - goal[k].y - std::sqrt((std::max)(reach * reach - flat, 0.0f))) * state.feet[k].contact);
        }
        const Vec3 moved = middle + Vec3{ 0, state.sink * W - (std::min)(lower, 0.4f * H), 0 };
        {
            const i32 above = parentOf(skel, rig.body);
            const Quat now = turnOf(skel, pose, rig.body);
            pose.positions[static_cast<usize>(rig.body)] = above >= 0 ? model[static_cast<usize>(above)].inverse().transformPoint(moved) : moved;
            setTurn(skel, pose, rig.body, turn * now);
        }

        // ---- the legs ----
        for (usize k = 0; k < n; ++k)
        {
            const Leg& leg = rig.legs[k];
            const i32 foot = leg.bones.back();
            if (leg.bones.size() == 3)
            {
                const Vec3 hip = boneModelMatrix(skel, pose, leg.bones[0]).getTranslation(), knee = boneModelMatrix(skel, pose, leg.bones[1]).getTranslation(), end = boneModelMatrix(skel, pose, foot).getTranslation();
                const Vec3 line = (end - hip).normalized();
                Vec3 bend = (knee - hip) - line * Vec3::dot(knee - hip, line);
                if (bend.length() < 0.01f * leg.length) bend = Vec3{ 0, 0, 1 } * (0.01f * leg.length) + bend;  // straight: knees go forward
                (void)solveTwoBoneIK(skel, pose, leg.bones[0], leg.bones[1], foot, goal[k], hip + bend.normalized() * leg.length + (goal[k] - hip) * 0.5f, 1.0f);
            }
            else (void)solveFabrikIK(skel, pose, leg.bones, goal[k], 1.0f, 16, 0.001f * H);
            // The foot looks where the clip turned it, and lies on the ground while it stands.
            const Vec3 up = state.feet[k].normal, axis = Vec3::cross({ 0, 1, 0 }, up);
            Quat flat = Quat::identity();
            if (const f32 l = axis.length(); l > 1e-3f)
                flat = Quat::fromAxisAngle(axis / l, (std::min)(std::asin((std::min)(l, 1.0f)), 0.7f) * std::clamp(s.tilt, 0.0f, 1.0f) * mix(0.35f, 1.0f, state.feet[k].contact) * W);
            setTurn(skel, pose, foot, flat * was[k]);
        }
    }

    AimRig findAim(const SkeletonAsset& skel, std::span<const std::string> bones, const std::string& pointer)
    {
        AimRig rig;
        rig.pointer = pointer.empty() ? -1 : skel.findBone(pointer);
        for (const std::string& b : bones) if (const i32 i = skel.findBone(b); i >= 0) rig.spine.push_back(i);
        if (rig.spine.empty())
        {
            // From what the legs hang on up to where the arms (or the head) begin.
            const LegRig legs = findLegs(skel);
            i32 end = rig.pointer;
            if (end < 0) for (const char* name : { "Chest", "Spine2", "Spine1", "Spine", "Neck", "Head" }) if (end < 0) end = skel.findBone(name);
            std::vector<i32> way;
            for (i32 b = end; b >= 0 && b != legs.body; b = parentOf(skel, b)) way.push_back(b);
            std::ranges::reverse(way);
            // Not into an arm: the first bone that lies well beside the middle ends it.
            Pose rest;
            rest.setRestPose(skel);
            for (const i32 b : way)
            {
                if (std::abs(boneModelMatrix(skel, rest, b).getTranslation().x) > 0.03f * legs.height || rig.spine.size() == 4) break;
                rig.spine.push_back(b);
            }
            if (rig.spine.empty() && end >= 0) rig.spine.push_back(end);
        }
        std::ranges::sort(rig.spine);  // parents come first in a skeleton
        if (rig.pointer < 0 && !rig.spine.empty()) rig.pointer = rig.spine.back();
        return rig;
    }

    void aimSpine(const SkeletonAsset& skel, const AimRig& rig, const AimSettings& s, const Vec3& target, bool on, f32 dt, AimState& state, Pose& pose)
    {
        if (rig.spine.empty() || rig.pointer < 0 || pose.boneCount() != skel.bones.size()) return;
        const Quat rest = [&] { Quat q = Quat::identity(); for (i32 b = rig.pointer; b >= 0; b = parentOf(skel, b)) q = skel.bones[static_cast<usize>(b)].restRotation * q; return q.normalized(); }();
        const auto points = [&] { return (turnOf(skel, pose, rig.pointer) * rest.conjugate()).rotate(s.axis.normalized()).normalized(); };
        const auto wanted = [&] { return (target - boneModelMatrix(skel, pose, rig.pointer).getTranslation()).normalized(); };
        const auto yawOf = [](const Vec3& d) { return std::atan2(d.x, d.z); };
        const auto pitchOf = [](const Vec3& d) { return std::asin(std::clamp(d.y, -1.0f, 1.0f)); };

        const Vec3 is = points(), want = wanted();
        f32 yaw = std::remainder(yawOf(want) - yawOf(is), kTwoPi), pitch = pitchOf(want) - pitchOf(is);
        const f32 weight = std::clamp(s.weight, 0.0f, 1.0f);
        const bool reach = on && std::abs(yaw) <= s.sideways * 1.15f && std::abs(pitch) <= s.up * 1.3f;
        if (reach) { yaw = std::clamp(yaw, -s.sideways, s.sideways) * weight; pitch = std::clamp(pitch, -s.up, s.up) * weight; }
        else yaw = pitch = 0.0f;
        state.inReach = reach;
        const f32 most = dt <= 0.0f ? 1e9f : s.speed * dt, k = follow(18.0f, dt);
        state.yaw   += std::clamp((yaw - state.yaw) * k, -most, most);
        state.pitch += std::clamp((pitch - state.pitch) * k, -most, most);
        const bool there = reach && std::abs(yaw - state.yaw) + std::abs(pitch - state.pitch) < 0.02f && weight > 0.999f;
        if (std::abs(state.yaw) + std::abs(state.pitch) > 1e-4f)
        {
            const f32 share = 1.0f / static_cast<f32>(rig.spine.size());
            for (const i32 b : rig.spine)
            {
                const Vec3 d = points();
                const Vec3 side = Vec3{ d.z, 0.0f, -d.x }.normalized();
                setTurn(skel, pose, b, Quat::fromAxisAngle({ 0, 1, 0 }, state.yaw * share) * Quat::fromAxisAngle(side, -state.pitch * share) * turnOf(skel, pose, b));
            }
            // What is left: turning moves the pointer, so the way to the target has changed a little.
            for (u32 round = 0; there && round < 3; ++round)
                for (const i32 b : rig.spine) setTurn(skel, pose, b, Quat::slerp(Quat::identity(), between(points(), wanted()), share * 1.5f) * turnOf(skel, pose, b));
        }
        state.off = std::acos(std::clamp(Vec3::dot(points(), wanted()), -1.0f, 1.0f));
    }

    bool bendMove(Scene& scene, const AssetDatabase& assets, ecs::EntityId character, const DVec3& at, const f32* yaw, f32 from, f32 to)
    {
        const ecs::EntityId who = characterOf(scene, character);
        bool any = false;
        scene.registry().each<SkinnedMeshComponent>([&](ecs::EntityId e, SkinnedMeshComponent& sk) {
            if (e != who && characterOf(scene, e) != who) return;
            for (usize i = sk.layers.size(); i-- > 0;)
            {
                AnimLayer& l = sk.layers[i];
                if (l.leaving || (l.slot != AnimLayer::OneShot && l.slot != AnimLayer::Action)) continue;
                const AnimClipAsset* clip = assets.animClip(l.clip);
                l.bent     = true;
                l.bentAt   = at;
                l.bentTurn = yaw != nullptr;
                l.bentYaw  = yaw ? *yaw : 0.0f;
                l.bentFrom = (std::max)(from, 0.0f);
                l.bentTo   = to > from ? to : clip ? clip->duration : from + 0.5f;
                any = true;
                break;
            }
        });
        return any;
    }

    bool groundBelow(const Scene& scene, const DVec3& at, f32 reach, ecs::EntityId ignore, f32& height, Vec3& normal)
    {
        f32 h = 0.0f;
        Vec3 n{ 0, 1, 0 };
        if (groundFor(scene, at, h, n)) { height = h; normal = n; }
        else { height = 0.0f; normal = { 0, 1, 0 }; }  // the flat floor the controller stands on (SimPhysics)
        physics::RayHit hit{};
        if (physics::SimPhysics::raycast(scene, (at + DVec3(Vec3{ 0, reach, 0 })).toFloat(), { 0, -1, 0 }, reach * 2.0f, hit, ignore) && hit.normal.y > 0.3f)
        {
            const f32 top = static_cast<f32>(at.y) + reach - hit.distance;
            if (top > height || std::abs(height - static_cast<f32>(at.y)) > reach) { height = top; normal = hit.normal; }
        }
        return std::abs(height - static_cast<f32>(at.y)) <= reach;
    }

    bool findLedge(const Scene& scene, ecs::EntityId character, f32 reach, f32 lowest, f32 highest, DVec3& edge, f32& yaw)
    {
        const ecs::EntityId who = characterOf(scene, character);
        if (!scene.isValid(who) || highest <= lowest) return false;
        const TransformComponent& t = scene.registry().get<TransformComponent>(who);
        const Vec3 ahead = t.rotation.rotate({ 0, 0, 1 }), way = Vec3{ ahead.x, 0.0f, ahead.z }.normalized();
        const f32 middle = (lowest + highest) * 0.5f, half = (highest - lowest) * 0.5f;
        const auto top = [&](f32 far1, f32& h) {
            Vec3 n{};
            return groundBelow(scene, t.position + DVec3(way * far1 + Vec3{ 0, middle, 0 }), half, who, h, n) && n.y > 0.7f;
        };
        f32 h = 0.0f, before = 0.0f, found = -1.0f;
        for (f32 d = 0.1f; d <= reach; d += 0.1f) { if (top(d, h)) { found = d; break; } before = d; }
        if (found < 0.0f) return false;
        for (u32 i = 0; i < 6; ++i) { const f32 m = (before + found) * 0.5f; f32 hm = 0.0f; if (top(m, hm)) { found = m; h = hm; } else before = m; }
        edge = t.position + DVec3(way * found);
        edge.y = h;
        yaw = std::atan2(way.x, way.z);
        physics::RayHit wall;  // straight at the wall below the edge
        const Vec3 eye = (t.position + DVec3{ 0.0, static_cast<f64>(h) - t.position.y - 0.08, 0.0 }).toFloat();
        if (physics::SimPhysics::raycast(scene, eye, way, found + 0.3f, wall, who) && std::abs(wall.normal.y) < 0.3f) yaw = std::atan2(-wall.normal.x, -wall.normal.z);
        return true;
    }
}
