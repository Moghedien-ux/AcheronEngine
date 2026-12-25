// T26.4: self-test of Anim/BodyPlacement.h: two and four legs over stairs, slopes and rocks, an aim, and one jump onto three ledges.
#include <Acheron/Anim/BodyPlacement.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::anim
{
    using namespace content;
    using namespace world;

    namespace
    {
        using HeightAt = std::function<f32(f32 x, f32 z)>;

        // Hips, spine, head, tail, and four legs of three joints and a hoof; the hind ones bend the other way.
        SkeletonAsset fourLegs()
        {
            SkeletonAsset s;
            s.name = "Four Legs";
            const auto add = [&](const char* name, i32 above, Vec3 at) { BoneInfo b; b.name = name; b.parentIndex = above; b.restPosition = at; s.bones.push_back(std::move(b)); return static_cast<i32>(s.bones.size()) - 1; };
            const i32 root = add("Root", -1, {}), hips = add("Hips", root, { 0, 0.95f, -0.45f }), chest = add("Chest", hips, { 0, 0.03f, 0.85f });
            const i32 neck = add("Neck", chest, { 0, 0.25f, 0.25f });
            add("Head", neck, { 0, 0.20f, 0.20f });
            const i32 tail = add("Tail", hips, { 0, 0.0f, -0.20f });
            add("TailEnd", add("TailMiddle", tail, { 0, -0.30f, -0.12f }), { 0, -0.45f, -0.05f });  // hangs down to 0.2 m
            for (const f32 x : { -0.18f, 0.18f })
            {
                const bool l = x < 0.0f;
                const i32 a = add(l ? "ThighL" : "ThighR", hips, { x, -0.08f, 0 }), b = add(l ? "ShinL" : "ShinR", a, { 0, -0.36f, 0.10f }), c = add(l ? "HockL" : "HockR", b, { 0, -0.25f, -0.16f });
                add(l ? "HoofBackL" : "HoofBackR", c, { 0, -0.22f, 0.04f });
                const i32 d = add(l ? "ArmL" : "ArmR", chest, { x, -0.10f, 0 }), f = add(l ? "ForeL" : "ForeR", d, { 0, -0.36f, -0.06f }), g = add(l ? "CannonL" : "CannonR", f, { 0, -0.27f, 0.07f });
                add(l ? "HoofFrontL" : "HoofFrontR", g, { 0, -0.21f, 0.0f });
            }
            return s;
        }

        struct Walk { f32 worstGap{ 0 }, worstSink{ 0 }, worstJump{ 0 }, pitch{ 0 }; u32 stood{ 0 }; };

        // Walks `metres` along z over the ground; the body stands where a controller would put it. Feet are led on arcs, as a clip would.
        std::string walk(const SkeletonAsset& skel, const HeightAt& height, bool steps, f32 metres, f32 stride, f32 lifted, f32 most, f32 dt, Walk& out)
        {
            const LegRig rig = findLegs(skel);
            FeetState state;
            Pose pose, flat;
            flat.setRestPose(skel);
            std::vector<Vec3> last(rig.legs.size());
            std::vector<bool> stood(rig.legs.size());
            constexpr f32 kSpeed = 1.3f;
            f32 y = height(0, 0);
            const FeetSettings settings{ most, most, 1.0f, 1.0f, 1.0f };
            for (f32 t = 0.0f; t * kSpeed < metres; t += dt)
            {
                const f32 z = t * kSpeed, cycle = t * kSpeed / stride;
                std::vector<f32> lift(rig.legs.size());  // what the clip itself lifts a foot
                const f32 before = y;
                y = height(0, z);
                pose = flat;
                for (usize k = 0; k < rig.legs.size(); ++k)
                {
                    const Leg& leg = rig.legs[k];
                    const f32 u = cycle + (((k & 1u) != 0) != (k >= 2) ? 0.5f : 0.0f), part = u - std::floor(u);  // half the time on the ground
                    const f32 swing = part < 0.5f ? 0.0f : (part - 0.5f) * 2.0f;
                    const f32 along = part < 0.5f ? (0.25f - part) : -0.25f + 0.5f * swing * swing * (3.0f - 2.0f * swing);
                    const Vec3 to = leg.rest + Vec3{ 0, lifted * std::sin(swing * kPi), along * stride };
                    (void)solveFabrikIK(skel, pose, leg.bones, to, 1.0f, 24, 0.0005f);
                    lift[k] = (std::max)(boneModelMatrix(skel, pose, leg.bones.back()).getTranslation().y - leg.rest.y, 0.0f);
                }
                placeFeet(skel, rig, settings, [&](const Vec3& p, f32& h, Vec3& n) {
                    const f32 wz = z + p.z, e = 0.01f;
                    h = height(p.x, wz) - y;
                    n = Vec3{ height(p.x - e, wz) - height(p.x + e, wz), 2.0f * e, height(p.x, wz - e) - height(p.x, wz + e) }.normalized();
                    if (n.y < 0.5f) n = { 0, 1, 0 };  // the rim of a step
                    return std::abs(h) <= most;
                }, dt, Vec3{ 0, y - before, t > 0.0f ? kSpeed * dt : 0.0f }, state, pose);
                for (usize k = 0; k < rig.legs.size(); ++k)
                {
                    const Leg& leg = rig.legs[k];
                    const Vec3 p = boneModelMatrix(skel, pose, leg.bones.back()).getTranslation();
                    const Vec3 inWorld{ p.x, p.y + y, p.z + z };
                    // A centimetre at the rim of a step does not count, on either side.
                    const auto around = [&](f32 at, f32 by, bool top) { f32 h = height(p.x, at); for (const f32 d : { -by, by }) h = top ? (std::max)(h, height(p.x, at + d)) : (std::min)(h, height(p.x, at + d)); return h; };
                    out.worstSink = (std::max)(out.worstSink, around(inWorld.z, 0.01f, false) - (p.y + y - leg.rest.y));
                    const bool now = state.feet[k].contact > 0.97f && Vec3{ inWorld.x - last[k].x, 0, inWorld.z - last[k].z }.length() < 0.25f * dt;  // it rests
                    if (t > 1.0f && now && stood[k])
                    {
                        // The ground under the toes may be the higher one: a foot on the rim of a step stands on it.
                        const f32 toes = (std::max)(around(inWorld.z, steps ? 0.035f : 0.0f, true), steps ? height(p.x, inWorld.z + leg.ahead * 0.8f) : -1e9f);
                        out.worstGap = (std::max)(out.worstGap, p.y + y - leg.rest.y - lift[k] - toes);
                        ++out.stood;
                    }
                    if (t > 0.1f) out.worstJump = (std::max)(out.worstJump, (inWorld - last[k]).length() / dt);
                    last[k]  = inWorld;
                    stood[k] = now;
                }
                out.pitch = state.pitch;
            }
            return out.stood < 20 ? "no foot ever stood" : std::string{};
        }

        std::string checkFeet(AssetDatabase& assets, std::string& said)
        {
            (void)loadBuiltinCreature(assets, AssetDatabase::idFromPath(kCreatureSkeleton));
            const SkeletonAsset* two = assets.skeleton(AssetDatabase::idFromPath(kCreatureSkeleton));
            if (!two) return "no creature skeleton";
            const SkeletonAsset four = fourLegs();
            const LegRig a = findLegs(*two), b = findLegs(four);
            const auto names = [](const SkeletonAsset& s, const LegRig& r) { std::string t; for (const Leg& l : r.legs) { for (const i32 i : l.bones) t += s.bones[static_cast<usize>(i)].name + ">"; t += " "; } return t; };
            if (a.legs.size() != 2) return std::format("the creature has {} legs: {}", a.legs.size(), names(*two, a));
            if (b.legs.size() != 4 || b.body != four.findBone("Hips")) return std::format("the four-legged one has {} legs: {}", b.legs.size(), names(four, b));
            said += "legs " + names(*two, a) + "| " + names(four, b);

            // Even ground changes nothing.
            {
                Pose p, was;
                p.setRestPose(four);
                was = p;
                FeetState st;
                placeFeet(four, b, {}, [](const Vec3&, f32& h, Vec3& n) { h = 0; n = { 0, 1, 0 }; return true; }, 0.016f, {}, st, p);
                for (i32 i = 0; i < static_cast<i32>(four.bones.size()); ++i)
                    if ((boneModelMatrix(four, p, i).getTranslation() - boneModelMatrix(four, was, i).getTranslation()).length() > 0.003f) return "even ground moves " + four.bones[static_cast<usize>(i)].name;
            }
            const HeightAt stairs = [](f32, f32 z) { return 0.17f * std::floor((std::max)(z, 0.0f) / 0.30f); };
            const HeightAt down   = [](f32, f32 z) { return -0.17f * std::floor((std::max)(z, 0.0f) / 0.30f); };
            const HeightAt slope  = [](f32, f32 z) { return 0.36f * z; };  // 20 degrees
            const HeightAt rocks  = [](f32 x, f32 z) { return 0.10f * std::sin(z * 2.3f + x * 5.0f) + 0.05f * std::sin(z * 5.1f - x * 7.0f); };
            struct Case { const char* name; const HeightAt* h; f32 gap; };
            for (const f32 fps : { 60.0f, 30.0f, 144.0f })
                for (const Case& c : { Case{ "stairs up", &stairs, 0.05f }, Case{ "stairs down", &down, 0.05f }, Case{ "slope", &slope, 0.03f }, Case{ "rocks", &rocks, 0.03f } })
                    for (const SkeletonAsset* s : { two, &four })
                    {
                        Walk w;
                        const char* who = s == two ? "two legs" : "four legs";
                        if (const std::string e = walk(*s, *c.h, c.h == &stairs || c.h == &down, 8.0f, s == two ? 1.1f : 0.8f, 0.14f, 0.7f, 1.0f / fps, w); !e.empty()) return std::format("{}, {}: {}", c.name, who, e);
                        if (fps == 60.0f) said += std::format("| {} {}: {:.1f} cm over, {:.1f} cm under, {:.1f} m/s ", c.name, who, w.worstGap * 100.0f, w.worstSink * 100.0f, w.worstJump);
                        if (w.worstSink > 0.015f) return std::format("{}, {}, {} fps: a foot is {:.3f} m in the ground", c.name, who, fps, w.worstSink);
                        if (w.worstGap > c.gap) return std::format("{}, {}, {} fps: a standing foot floats {:.3f} m", c.name, who, fps, w.worstGap);
                        if (c.h == &slope && s == &four && std::abs(w.pitch + 0.345f) > 0.06f) return std::format("the body leans {:.2f} rad on a slope of 0.35", w.pitch);
                    }
            return {};
        }

        std::string checkAim(AssetDatabase& assets, std::string& said)
        {
            const SkeletonAsset& skel = *assets.skeleton(AssetDatabase::idFromPath(kCreatureSkeleton));
            const AimRig rig = findAim(skel, {}, {});
            if (rig.spine.empty()) return "the creature has no spine";
            f32 worst = 0.0f;
            const Vec3 from = [&] { Pose p; p.setRestPose(skel); return boneModelMatrix(skel, p, rig.pointer).getTranslation(); }();
            for (const f32 yaw : { -1.1f, -0.4f, 0.0f, 0.6f, 1.1f })
                for (const f32 pitch : { -0.6f, 0.0f, 0.7f })
                {
                    AimState st;
                    f32 before = 0.0f;
                    for (u32 i = 0; i < 60; ++i)
                    {
                        Pose p;
                        p.setRestPose(skel);
                        aimSpine(skel, rig, {}, from + Vec3{ std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch) } * 6.0f, true, 1.0f / 60.0f, st, p);
                        if (std::abs(st.yaw - before) > 6.0f / 60.0f + 1e-3f) return "it turns faster than it may";
                        before = st.yaw;
                    }
                    worst = (std::max)(worst, st.off);
                    if (!st.inReach || st.off > 0.01f) return std::format("aiming at yaw {:.1f}, pitch {:.1f} is {:.3f} rad off", yaw, pitch, st.off);
                }
            AimState st;
            Pose p, rest;
            rest.setRestPose(skel);
            for (u32 i = 0; i < 90; ++i) { p = rest; aimSpine(skel, rig, {}, from + Vec3{ i < 30 ? 3.0f : 0.5f, 0, i < 30 ? 3.0f : -6.0f }, true, 1.0f / 60.0f, st, p); }
            if (st.inReach || std::abs(st.yaw) > 0.01f) return "what is behind it is not let go";
            said += std::format("| aim {} bones, {:.2f} deg off ", rig.spine.size(), worst * kRadToDeg);
            return {};
        }

        // One clip: 1.3 m ahead and 1 m up within 0.8 s.
        std::string checkJump(AssetDatabase& assets, std::string& said)
        {
            const u64 skelId = AssetDatabase::idFromPath(kCreatureSkeleton);
            const SkeletonAsset& skel = *assets.skeleton(skelId);
            AnimClipAsset clip;
            clip.name = "Vault"; clip.duration = 1.0f; clip.frameRate = 30.0f; clip.looping = false; clip.rootMotion = clip.rootMotionY = true;
            BoneTrack root;
            root.boneIndex = 0;
            root.boneName  = skel.bones[0].name;
            for (u32 i = 0; i <= 30; ++i)
            {
                const f32 t = static_cast<f32>(i) / 30.0f, k = std::clamp((t - 0.1f) / 0.7f, 0.0f, 1.0f);
                root.positions.push_back({ t, skel.bones[0].restPosition + Vec3{ 0, std::sin(k * kPi * 0.5f) + 0.15f * std::sin(k * kPi), 1.3f * k * k } });
            }
            clip.tracks.push_back(std::move(root));
            const u64 vault = assets.addAnimClip("selftest://vault", std::move(clip));
            for (const f32 fps : { 60.0f, 30.0f, 144.0f })
                for (const f32 high : { 0.6f, 1.0f, 1.6f })
                {
                    Scene scene;
                    physics::SimPhysics physics;
                    const ecs::EntityId box = scene.createEntity("Ledge");
                    scene.transform(box).position = { 0, high * 0.5, 2.6 };
                    auto& c = scene.registry().emplace<ColliderComponent>(box);
                    c.shape = ColliderShape::Box;
                    c.halfExtents = { 2.0f, high * 0.5f, 1.5f };  // its edge at z = 1.1
                    const ecs::EntityId who = spawnCreature(scene, assets, {}, 0.0f, false);
                    auto& cc = scene.registry().emplace<CharacterControllerComponent>(who);
                    cc.enablePlayerInput = false; cc.radius = 0.3f; cc.height = 1.5f;
                    const f32 dt = 1.0f / fps;
                    const auto frame = [&] { physics.step(scene, dt); updateSceneAnimations(scene, assets, dt, true, nullptr, true, nullptr); scene.updateTransforms(); };
                    scene.updateTransforms();
                    for (u32 i = 0; i < 10; ++i) frame();
                    DVec3 edge{};
                    f32 yaw = 0.0f;
                    if (!findLedge(scene, who, 1.8f, 0.4f, 2.2f, edge, yaw)) return std::format("no ledge found at {} m", high);
                    if (std::abs(edge.y - high) > 0.01 || std::abs(edge.z - 1.1) > 0.02 || std::abs(yaw) > 0.01f) return std::format("the ledge of {} m is seen at {:.3f}, {:.3f}, yaw {:.2f}", high, edge.y, edge.z, yaw);
                    const DVec3 goal = edge + DVec3{ 0.0, 0.0, 0.4 };
                    if (!playOneShot(scene, assets, who, vault, {})) return "the jump does not play";
                    const f32 turned = 0.5f;
                    if (!bendMove(scene, assets, who, goal, &turned, 0.1f, 0.8f)) return "the jump cannot be bent";
                    DVec3 before = scene.transform(who).position;
                    f32 time = 0.0f, fastest = 0.0f, reached = -1.0f;
                    while (time < 1.5f)
                    {
                        frame();
                        time += dt;
                        const DVec3 now = scene.transform(who).position;
                        fastest = (std::max)(fastest, static_cast<f32>((now - before).length()) / dt);
                        before = now;
                        if (reached < 0.0f && (now - goal).length() < 0.02) reached = time;
                    }
                    const f64 off = (scene.transform(who).position - goal).length();
                    const Vec3 ahead = scene.transform(who).rotation.rotate({ 0, 0, 1 });
                    if (off > 0.02) return std::format("a jump onto {} m at {} fps ends {:.3f} m beside its place", high, fps, off);
                    if (std::abs(std::atan2(ahead.x, ahead.z) - turned) > 0.02f) return std::format("it looks along {:.2f} and not {:.2f}", std::atan2(ahead.x, ahead.z), turned);
                    if (reached < 0.7f || reached > 0.87f) return std::format("it is there after {:.2f} s", reached);
                    if (!scene.registry().get<CharacterControllerComponent>(who).grounded) return "it does not stand on the ledge";
                    if (fastest > 8.0f) return std::format("it moves with {:.1f} m/s on the way", fastest);
                    if (fps == 60.0f) said += std::format("| jump onto {} m: {:.1f} mm off after {:.2f} s ", high, off * 1000.0, reached);
                }
            return {};
        }

        // The whole way: component, colliders, controller, clip.
        std::string checkScene(AssetDatabase& assets, std::string& said)
        {
            f64 spent[2]{};
            f32 gap[2]{};  // the 95th of 100 frames: a clip that slides a foot off a step needs a moment to come down
            for (const bool placed : { false, true })
            {
                Scene scene;
                physics::SimPhysics physics;
                for (u32 i = 0; i < 12; ++i)
                {
                    const ecs::EntityId step = scene.createEntity("Step");
                    const f32 top = 0.16f * static_cast<f32>(i + 1);
                    scene.transform(step).position = { 0, top * 0.5, 1.5 + 0.32 * i };
                    auto& c = scene.registry().emplace<ColliderComponent>(step);
                    c.shape = ColliderShape::Box;
                    c.halfExtents = { 1.5f, top * 0.5f, 0.16f };
                }
                const ecs::EntityId who = spawnCreature(scene, assets, {}, 0.0f, true);
                auto& cc = scene.registry().emplace<CharacterControllerComponent>(who);
                cc.enablePlayerInput = false; cc.radius = 0.3f; cc.height = 1.5f; cc.aiMove = { 0, 0, 1.0f };
                scene.registry().emplace<FeetComponent>(who).enabled = placed;
                ecs::EntityId body = ecs::kNullEntity;
                for (const ecs::EntityId c : scene.childrenOf(who)) if (scene.name(c) == "Creature Body") body = c;
                const SkeletonAsset& skel = *assets.skeleton(scene.registry().get<SkinnedMeshComponent>(body).skeleton.id);
                const LegRig rig = findLegs(skel);
                scene.updateTransforms();
                std::vector<f32> gaps;
                for (u32 i = 0; i < 270; ++i)
                {
                    physics.step(scene, 1.0f / 60.0f);
                    const auto t0 = std::chrono::steady_clock::now();
                    updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
                    spent[placed] += std::chrono::duration<f64, std::micro>(std::chrono::steady_clock::now() - t0).count() / 270.0;
                    scene.updateTransforms();
                    if (i < 120) continue;
                    const auto& sk = scene.registry().get<SkinnedMeshComponent>(body);
                    const TransformComponent& t = scene.transform(body);
                    f32 lowest = 1e9f;  // one foot carries it
                    for (const Leg& leg : rig.legs)
                    {
                        const DVec3 p = t.worldPosition + DVec3(t.world.transformVector(sk.boneModelPositions[static_cast<usize>(leg.bones.back())]));
                        f32 h = 0.0f, toes = 0.0f;  // toes on the next step carry it too
                        Vec3 n{};
                        if (groundBelow(scene, p, 1.0f, who, h, n) && groundBelow(scene, p + DVec3{ 0, 0, leg.ahead * 0.8 }, 1.0f, who, toes, n)) lowest = (std::min)(lowest, static_cast<f32>(p.y) - leg.rest.y - (std::max)(h, toes));
                    }
                    gaps.push_back(std::abs(lowest));
                }
                std::ranges::sort(gaps);
                gap[placed] = gaps[gaps.size() * 95 / 100];
            }
            said += std::format("| creature on real stairs: the lower foot {:.1f} cm off (95 %), without {:.1f} cm; {:.0f} us per frame, without {:.0f}", gap[1] * 100.0f, gap[0] * 100.0f, spent[1], spent[0]);
            return gap[1] > 0.07f || gap[1] > gap[0] ? std::format("on real stairs its lower foot is {:.3f} m off the ground, without the component {:.3f} m", gap[1], gap[0]) : std::string{};
        }
    }

    std::string checkBodyPlacement(AssetDatabase& assets)
    {
        std::string said, wrong = checkFeet(assets, said);
        if (wrong.empty()) wrong = checkAim(assets, said);
        if (wrong.empty()) wrong = checkJump(assets, said);
        if (wrong.empty()) wrong = checkScene(assets, said);
        ACH_LOG_INFO("SelfTest", "T26.4: {}", said);
        return wrong;
    }
}
