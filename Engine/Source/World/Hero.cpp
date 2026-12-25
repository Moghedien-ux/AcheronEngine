#include <Acheron/World/Hero.h>
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::world
{
    using content::AnimClipAsset;
    using content::AssetDatabase;
    using content::BoneTrack;
    using content::FloatCurve;
    using content::SkeletonAsset;

    namespace
    {
        constexpr f32 kDeg = kPi / 180.0f;

        f32 sat(f32 x) { return std::clamp(x, 0.0f, 1.0f); }
        f32 smooth(f32 x) { x = sat(x); return x * x * (3.0f - 2.0f * x); }
        f32 mix(f32 a, f32 b, f32 t) { return a + (b - a) * t; }
        Vec3 mix(const Vec3& a, const Vec3& b, f32 t) { return a + (b - a) * t; }
        f32 follow(f32 rate, f32 dt) { return 1.0f - std::exp(-rate * dt); }  // share of the way covered in dt
        f32 wrapAngle(f32 a) { return std::remainder(a, kTwoPi); }
        Quat pitched(f32 degrees) { return Quat::fromAxisAngle({ 1, 0, 0 }, degrees * kDeg); }  // + bends forwards (a leg: backwards)
        Quat yawed(f32 degrees) { return Quat::fromAxisAngle({ 0, 1, 0 }, degrees * kDeg); }
        Quat rolled(f32 degrees) { return Quat::fromAxisAngle({ 0, 0, 1 }, degrees * kDeg); }

        // The bones this file moves, found by name; [0] right, [1] left.
        struct Rig
        {
            struct Side { i32 clavicle, upperArm, forearm, hand, thigh, shin, foot, toes; Vec3 hip, ankle, ball, elbowAxis; };
            i32 hips{ -1 }, spine1{ -1 }, spine2{ -1 }, chest{ -1 }, neck{ -1 }, head{ -1 };
            std::array<i32, 8> tail{};
            Side side[2]{};
            f32 legLength{ 0.0f };
            u64 skeleton{ 0 };
            bool valid{ false };
        };

        const Rig& rigOf(const SkeletonAsset& s)
        {
            thread_local Rig rig;
            if (rig.valid && rig.skeleton == s.id) return rig;
            rig = {};
            rig.skeleton = s.id;
            bool all = true;
            const auto bone = [&](const std::string& name) { const i32 b = s.findBone(name); all &= b >= 0; return b; };
            const auto at = [&](i32 b) { Vec3 p{}; for (; b >= 0; b = s.bones[static_cast<usize>(b)].parentIndex) p += s.bones[static_cast<usize>(b)].restPosition; return p; };
            rig.hips = bone("Hips"); rig.spine1 = bone("Spine1"); rig.spine2 = bone("Spine2"); rig.chest = bone("Chest"); rig.neck = bone("Neck"); rig.head = bone("Head");
            for (usize i = 0; i < 8; ++i) rig.tail[i] = bone(std::format("Tail{}", i + 1));
            for (i32 k = 0; k < 2; ++k)
            {
                Rig::Side& o = rig.side[k];
                const std::string tag = k ? "L" : "R";
                o.clavicle = bone("Clavicle" + tag); o.upperArm = bone("UpperArm" + tag); o.forearm = bone("Forearm" + tag); o.hand = bone("Hand" + tag);
                o.thigh = bone("Thigh" + tag); o.shin = bone("Shin" + tag); o.foot = bone("Foot" + tag); o.toes = bone("Toes" + tag);
                if (!all) return rig;
                o.hip = at(o.thigh); o.ankle = at(o.foot); o.ball = at(o.toes);
                o.elbowAxis = Vec3::cross(at(o.hand) - at(o.forearm), Vec3{ 0, 0, 1 }).normalized();
            }
            rig.legLength = (at(rig.side[0].shin) - rig.side[0].hip).length() + (rig.side[0].ankle - at(rig.side[0].shin)).length();
            rig.valid = true;
            return rig;
        }

        // How it moves at a speed. A cycle is two steps; `duty` is the share of it a foot stands.
        struct Gait
        {
            f32 speed, stride, duty, centre;   // m/s, m per cycle, -, m: where the middle of a stand is, seen from the hips
            f32 lift, strike, off;             // m; degrees of the foot when it lands (< 0: heel first) and leaves
            f32 drop, bob, lean;               // m, m, degrees
            f32 arm, elbow, twist;             // degrees
        };
        constexpr Gait kGaits[] = {
            { 0.0f, 0.55f, 0.72f, -0.03f, 0.045f,  -4.0f, 14.0f, 0.010f, 0.004f,  2.0f,  6.0f, 18.0f,  2.0f },
            { 1.5f, 1.25f, 0.61f, -0.08f, 0.075f, -14.0f, 36.0f, 0.022f, 0.010f,  5.0f, 22.0f, 24.0f,  6.0f },
            { 4.4f, 2.75f, 0.31f, -0.10f, 0.230f,  -3.0f, 48.0f, 0.070f, 0.034f, 13.0f, 42.0f, 84.0f, 10.0f },
            { 7.5f, 3.75f, 0.23f, -0.10f, 0.330f,   8.0f, 56.0f, 0.085f, 0.044f, 21.0f, 58.0f, 96.0f, 13.0f },
        };

        struct FootPose { Vec3 ankle{}; f32 pitch{ 0.0f }; f32 contact{ 1.0f }; };  // root space; degrees, + = toes down

        // The foot turned by `pitch` about its ball or heel, which stays at `flatZ`.
        FootPose standing(const Rig::Side& s, f32 flatZ, f32 pitch)
        {
            const Vec3 ankle{ s.ankle.x, s.ankle.y, flatZ };
            const Vec3 pivot = pitch > 0.0f ? Vec3{ s.ankle.x, 0.0f, flatZ + s.ball.z - s.ankle.z } : Vec3{ s.ankle.x, 0.0f, flatZ - 0.045f };
            return { pivot + pitched(pitch).rotate(ankle - pivot), pitch, 1.0f };
        }

        FootPose stand(const Rig::Side& s, const Gait& g, f32 t)  // t: 0 lands .. 1 leaves
        {
            f32 pitch = g.strike * (1.0f - smooth(t / 0.18f));
            if (t > 0.5f) pitch = g.off * smooth((t - 0.5f) / 0.5f) * smooth((t - 0.5f) / 0.5f);
            return standing(s, s.ankle.z + g.centre + (0.5f - t) * g.stride * g.duty, pitch);
        }

        // `phase` in cycles, this foot's own.
        FootPose stepping(const Rig::Side& s, const Gait& g, f32 phase)
        {
            if (phase < g.duty) return stand(s, g, phase / g.duty);
            const f32 w = (phase - g.duty) / (1.0f - g.duty);
            const FootPose a = stand(s, g, 1.0f), b = stand(s, g, 0.0f);
            const f32 tangent = -0.55f * g.stride * (1.0f - g.duty);  // it leaves and lands with the speed of the ground
            const f32 w2 = w * w, w3 = w2 * w;
            FootPose o{};
            o.ankle   = mix(a.ankle, b.ankle, smooth(w));
            o.ankle.z = (2 * w3 - 3 * w2 + 1) * a.ankle.z + (w3 - 2 * w2 + w) * tangent + (3 * w2 - 2 * w3) * b.ankle.z + (w3 - w2) * tangent;
            o.ankle.y += g.lift * 4.0f * w * (1.0f - w) * (1.35f - 0.7f * w);
            o.pitch   = mix(a.pitch + 16.0f * std::sin((std::min)(w * 2.2f, 1.0f) * kPi), b.pitch, smooth(w * 1.15f));
            o.contact = 0.0f;
            return o;
        }

        // Model space rotation of a bone (all rest rotations of the creature are identity).
        Quat modelRotation(const SkeletonAsset& s, const anim::Pose& p, i32 bone)
        {
            Quat q = Quat::identity();
            for (; bone >= 0; bone = s.bones[static_cast<usize>(bone)].parentIndex) q = p.rotations[static_cast<usize>(bone)] * q;
            return q.normalized();
        }

        // Height of the ground (terrain or the top of a collider) near a place, at most `reach` above or below it.
        bool groundAt(const Scene& scene, const DVec3& at, f32 reach, ecs::EntityId ignore, f32& height, Vec3& normal)
        {
            bool found = false;
            f32 h = 0.0f;
            Vec3 n{ 0, 1, 0 };
            if (groundFor(scene, at, h, n)) { height = h; normal = n; found = true; }
            else { height = 0.0f; normal = { 0, 1, 0 }; found = true; }  // the flat floor the controller stands on (SimPhysics)
            physics::RayHit hit{};
            if (physics::SimPhysics::raycast(scene, (at + DVec3(Vec3{ 0, reach, 0 })).toFloat(), { 0, -1, 0 }, reach * 2.0f, hit, ignore) && hit.normal.y > 0.3f)
            {
                const f32 top = static_cast<f32>(at.y) + reach - hit.distance;
                if (top > height || std::abs(height - static_cast<f32>(at.y)) > reach) { height = top; normal = hit.normal; }
            }
            return found && std::abs(height - static_cast<f32>(at.y)) <= reach;
        }

        // ---- T22.4: procedural Hero clip generators (driven by Content/Animations/HeroLocomotion.achanimgraph) ----
        AnimClipAsset makeGaitClip(const SkeletonAsset& skel, const char* name, const Gait& g, f32 duration, f32 wayDeg, bool backwards)
        {
            const Rig& rig = rigOf(skel);
            AnimClipAsset clip{};
            clip.name      = name;
            clip.duration  = duration;
            clip.frameRate = 30.0f;
            clip.looping   = true;
            clip.tracks.resize(skel.bones.size());
            for (usize b = 0; b < skel.bones.size(); ++b)
            {
                clip.tracks[b].boneIndex = static_cast<i32>(b);
                clip.tracks[b].boneName  = skel.bones[b].name;
            }

            FloatCurve fcR{ "FootContactR", content::morphHash("FootContactR"), {} };
            FloatCurve fcL{ "FootContactL", content::morphHash("FootContactL"), {} };
            FloatCurve fpR{ "FootPitchR",   content::morphHash("FootPitchR"),   {} };
            FloatCurve fpL{ "FootPitchL",   content::morphHash("FootPitchL"),   {} };

            const f32 runs = smooth((g.speed - 2.0f) / 2.0f);
            const Quat sideways = yawed(wayDeg);
            const Vec3 hipsRest = skel.bones[static_cast<usize>(rig.hips)].restPosition;

            constexpr u32 kKeys = 32;
            for (u32 i = 0; i <= kKeys; ++i)
            {
                const f32 rawPhase = static_cast<f32>(i) / static_cast<f32>(kKeys);
                const f32 phase = backwards ? std::fmod(1.0f - rawPhase + 1.0f, 1.0f) : rawPhase;
                const f32 t = rawPhase * duration;

                anim::Pose pose;
                pose.setRestPose(skel);
                const auto rot = [&](i32 b) -> Quat& { return pose.rotations[static_cast<usize>(b)]; };

                const f32 a = phase * kTwoPi;
                const f32 swing = std::cos(a + 0.35f);
                const f32 lean  = g.lean;
                rot(rig.hips)   = yawed(wayDeg * 0.45f - swing * g.twist) * rolled(-swing * 1.2f) * pitched(lean * 0.35f);
                rot(rig.spine1) = yawed(wayDeg * -0.45f) * pitched(lean * 0.30f) * yawed(swing * g.twist * 0.65f);
                rot(rig.spine2) = pitched(lean * 0.25f) * yawed(swing * g.twist * 0.65f);
                rot(rig.chest)  = pitched(lean * 0.20f) * yawed(swing * g.twist * 0.65f);
                rot(rig.neck)   = pitched(4.0f - lean * 0.20f) * yawed(-swing * g.twist * 0.45f);
                rot(rig.head)   = pitched(-14.0f - lean * 0.55f) * yawed(-swing * g.twist * 0.45f);
                for (i32 k = 0; k < 2; ++k)
                {
                    const Rig::Side& s = rig.side[k];
                    const f32 sign = k ? -1.0f : 1.0f, leg = swing * sign;
                    const f32 hang = mix(31.0f, 24.0f, runs), back = mix(0.0f, 9.0f, runs);
                    rot(s.upperArm) = pitched(leg * g.arm + back) * rolled(-hang * sign);
                    rot(s.forearm)  = Quat::fromAxisAngle(s.elbowAxis, (g.elbow + (std::max)(0.0f, -leg) * mix(6.0f, 16.0f, runs)) * kDeg);
                }
                for (usize ti = 0; ti < rig.tail.size(); ++ti)
                {
                    const f32 wave = a - static_cast<f32>(ti) * 0.6f, u = static_cast<f32>(ti) / 7.0f;
                    rot(rig.tail[ti]) = yawed(std::sin(wave) * 5.0f * (0.4f + u)) * pitched(-mix(1.0f, 7.0f, runs) * (1.0f - u));
                }

                FootPose feet[2];
                for (i32 k = 0; k < 2; ++k)
                {
                    const Rig::Side& s = rig.side[k];
                    const f32 fp = std::fmod(phase + (k ? 0.5f : 0.0f), 1.0f);
                    FootPose walk = stepping(s, g, fp);
                    walk.ankle.x = s.ankle.x * mix(1.0f, 0.62f, runs);
                    if (wayDeg != 0.0f)
                    {
                        const Vec3 step = sideways.rotate({ 0, 0, walk.ankle.z - s.ankle.z });
                        walk.ankle.x += step.x;
                        walk.ankle.z  = s.ankle.z + step.z;
                        walk.pitch   *= std::abs(std::cos(wayDeg * kDeg));
                    }
                    feet[k] = walk;
                }

                Vec3& hips = pose.positions[static_cast<usize>(rig.hips)];
                hips = hipsRest + Vec3{ std::sin(a) * 0.012f, -g.drop + g.bob * std::cos(2.0f * a + mix(1.4f, 2.6f, runs)), std::sin(lean * kDeg) * -0.05f };
                const auto hipJoint = [&](i32 k) { return hips + rot(rig.hips).rotate(rig.side[k].hip - hipsRest); };
                f32 tooHigh = 0.0f;
                for (i32 k = 0; k < 2; ++k)
                {
                    const Vec3 j = hipJoint(k), d = feet[k].ankle - j;
                    const f32 flat = d.x * d.x + d.z * d.z, reach = rig.legLength * 0.992f;
                    const f32 highest = feet[k].ankle.y + std::sqrt((std::max)(reach * reach - flat, 0.0f));
                    tooHigh = (std::max)(tooHigh, (j.y - highest) * feet[k].contact);
                }
                hips.y -= std::clamp(tooHigh, 0.0f, 0.22f);

                for (i32 k = 0; k < 2; ++k)
                {
                    const Rig::Side& s = rig.side[k];
                    const Vec3 joint = hipJoint(k);
                    (void)anim::solveTwoBoneIK(skel, pose, s.thigh, s.shin, s.foot, feet[k].ankle, joint + Vec3{ s.hip.x * 0.5f, -0.2f, 1.6f }, 1.0f);
                    const Quat want = pitched(feet[k].pitch);
                    rot(s.foot) = (modelRotation(skel, pose, s.shin).conjugate() * want).normalized();
                    rot(s.toes) = pitched(-(std::max)(0.0f, feet[k].pitch) * mix(0.35f, 1.0f, feet[k].contact));
                }

                for (usize b = 0; b < skel.bones.size(); ++b)
                {
                    clip.tracks[b].rotations.push_back({ t, pose.rotations[b].normalized() });
                    if (static_cast<i32>(b) == rig.hips) clip.tracks[b].positions.push_back({ t, pose.positions[b] });
                }
                fcR.keys.push_back({ t, feet[0].contact });
                fcL.keys.push_back({ t, feet[1].contact });
                fpR.keys.push_back({ t, feet[0].pitch });
                fpL.keys.push_back({ t, feet[1].pitch });
            }
            clip.curves = { std::move(fcR), std::move(fcL), std::move(fpR), std::move(fpL) };
            (void)anim::compressAnimClip(clip, &skel, 0.001f);
            return clip;
        }

        AnimClipAsset makeJumpClip(const SkeletonAsset& skel, const char* name, f32 falls)
        {
            const Rig& rig = rigOf(skel);
            AnimClipAsset clip{};
            clip.name      = name;
            clip.duration  = 0.60f;
            clip.frameRate = 30.0f;
            clip.looping   = true;
            clip.tracks.resize(skel.bones.size());
            for (usize b = 0; b < skel.bones.size(); ++b)
            {
                clip.tracks[b].boneIndex = static_cast<i32>(b);
                clip.tracks[b].boneName  = skel.bones[b].name;
            }
            const Vec3 hipsRest = skel.bones[static_cast<usize>(rig.hips)].restPosition;

            for (u32 i = 0; i <= 12; ++i)
            {
                const f32 ph = static_cast<f32>(i) / 12.0f;
                const f32 t  = ph * clip.duration;
                const f32 breathe = std::sin(ph * kTwoPi) * 0.015f;

                anim::Pose pose;
                pose.setRestPose(skel);
                const auto rot = [&](i32 b) -> Quat& { return pose.rotations[static_cast<usize>(b)]; };

                rot(rig.spine1) = pitched(mix(6.0f, 10.0f, falls));
                rot(rig.spine2) = pitched(mix(4.0f, 6.0f, falls));
                rot(rig.head)   = pitched(mix(-10.0f, -18.0f, falls));
                for (i32 k = 0; k < 2; ++k)
                {
                    const Rig::Side& s = rig.side[k];
                    const f32 sign = k ? -1.0f : 1.0f;
                    rot(s.upperArm) = pitched(mix(-38.0f, -12.0f, falls) * (k ? 0.7f : 1.0f)) * rolled(mix(12.0f, 34.0f, falls) * sign * 0.6f);
                    rot(s.forearm)  = Quat::fromAxisAngle(s.elbowAxis, mix(70.0f, 38.0f, falls) * kDeg);
                }
                for (usize ti = 0; ti < rig.tail.size(); ++ti)
                    rot(rig.tail[ti]) = pitched(-5.0f + breathe * 60.0f);

                Vec3& hips = pose.positions[static_cast<usize>(rig.hips)];
                hips = hipsRest + Vec3{ 0.0f, breathe, 0.0f };
                for (i32 k = 0; k < 2; ++k)
                {
                    const Rig::Side& s = rig.side[k];
                    const FootPose up = k == 0
                        ? FootPose{ s.ankle + Vec3{ 0, mix(0.34f, 0.10f, falls), mix(0.16f, 0.10f, falls) }, mix(24.0f, 6.0f, falls), 0.0f }
                        : FootPose{ s.ankle + Vec3{ 0, mix(0.20f, 0.05f, falls), mix(-0.24f, -0.06f, falls) }, mix(44.0f, 16.0f, falls), 0.0f };
                    const Vec3 joint = hips + rot(rig.hips).rotate(s.hip - hipsRest);
                    (void)anim::solveTwoBoneIK(skel, pose, s.thigh, s.shin, s.foot, up.ankle, joint + Vec3{ s.hip.x * 0.5f, -0.2f, 1.6f }, 1.0f);
                    rot(s.foot) = (modelRotation(skel, pose, s.shin).conjugate() * pitched(up.pitch)).normalized();
                    rot(s.toes) = pitched(-(std::max)(0.0f, up.pitch) * 0.35f);
                }
                for (usize b = 0; b < skel.bones.size(); ++b)
                {
                    clip.tracks[b].rotations.push_back({ t, pose.rotations[b].normalized() });
                    if (static_cast<i32>(b) == rig.hips) clip.tracks[b].positions.push_back({ t, pose.positions[b] });
                }
            }
            clip.curves = {
                { "FootContactR", content::morphHash("FootContactR"), { { 0.0f, 0.0f }, { clip.duration, 0.0f } } },
                { "FootContactL", content::morphHash("FootContactL"), { { 0.0f, 0.0f }, { clip.duration, 0.0f } } },
            };
            (void)anim::compressAnimClip(clip, &skel, 0.001f);
            return clip;
        }

        AnimClipAsset makeLandClip(const SkeletonAsset& skel)
        {
            const Rig& rig = rigOf(skel);
            AnimClipAsset clip{};
            clip.name      = "Hero Land";
            clip.duration  = 0.35f;
            clip.frameRate = 30.0f;
            clip.looping   = false;
            clip.tracks.resize(skel.bones.size());
            for (usize b = 0; b < skel.bones.size(); ++b)
            {
                clip.tracks[b].boneIndex = static_cast<i32>(b);
                clip.tracks[b].boneName  = skel.bones[b].name;
            }
            const Vec3 hipsRest = skel.bones[static_cast<usize>(rig.hips)].restPosition;

            for (u32 i = 0; i <= 14; ++i)
            {
                const f32 u = static_cast<f32>(i) / 14.0f;
                const f32 t = u * clip.duration;
                // Smooth crouch dip peaking around u = 0.25 then springing back up
                const f32 crouch = std::sin((std::min)(u / 0.25f, 1.0f) * (kPi * 0.5f)) * (1.0f - smooth((u - 0.22f) / 0.78f));
                const f32 drop   = -0.15f * crouch;

                anim::Pose pose;
                pose.setRestPose(skel);
                const auto rot = [&](i32 b) -> Quat& { return pose.rotations[static_cast<usize>(b)]; };

                rot(rig.spine1) = pitched(12.0f * crouch);
                rot(rig.spine2) = pitched(8.0f * crouch);
                rot(rig.head)   = pitched(-14.0f * crouch);
                for (i32 k = 0; k < 2; ++k)
                {
                    const Rig::Side& s = rig.side[k];
                    const f32 sign = k ? -1.0f : 1.0f;
                    rot(s.upperArm) = pitched(-10.0f * crouch) * rolled((-28.0f - 12.0f * crouch) * sign);
                    rot(s.forearm)  = Quat::fromAxisAngle(s.elbowAxis, (28.0f + 26.0f * crouch) * kDeg);
                }
                for (usize ti = 0; ti < rig.tail.size(); ++ti)
                    rot(rig.tail[ti]) = pitched(-12.0f * crouch * (static_cast<f32>(ti) / 7.0f));

                Vec3& hips = pose.positions[static_cast<usize>(rig.hips)];
                hips = hipsRest + Vec3{ 0.0f, drop, -0.03f * crouch };
                for (i32 k = 0; k < 2; ++k)
                {
                    const Rig::Side& s = rig.side[k];
                    const Vec3 joint = hips + rot(rig.hips).rotate(s.hip - hipsRest);
                    (void)anim::solveTwoBoneIK(skel, pose, s.thigh, s.shin, s.foot, s.ankle, joint + Vec3{ s.hip.x * 0.5f, -0.2f, 1.6f }, 1.0f);
                    rot(s.foot) = modelRotation(skel, pose, s.shin).conjugate().normalized();
                }
                for (usize b = 0; b < skel.bones.size(); ++b)
                {
                    clip.tracks[b].rotations.push_back({ t, pose.rotations[b].normalized() });
                    if (static_cast<i32>(b) == rig.hips) clip.tracks[b].positions.push_back({ t, pose.positions[b] });
                }
            }
            clip.curves = {
                { "FootContactR", content::morphHash("FootContactR"), { { 0.0f, 1.0f }, { clip.duration, 1.0f } } },
                { "FootContactL", content::morphHash("FootContactL"), { { 0.0f, 1.0f }, { clip.duration, 1.0f } } },
            };
            (void)anim::compressAnimClip(clip, &skel, 0.001f);
            return clip;
        }
    }

    bool loadHeroClip(AssetDatabase& assets, u64 id)
    {
        if (id == 0) return false;
        const auto is = [&](const char* path) { return id == AssetDatabase::idFromPath(path); };
        auto ensureSkel = [&]() -> const SkeletonAsset& {
            const u64 sid = AssetDatabase::idFromPath(kCreatureSkeleton);
            if (!assets.skeleton(sid)) (void)assets.addSkeleton(kCreatureSkeleton, makeCreatureSkeleton());
            return *assets.skeleton(sid);
        };
        if (is("builtin://anim/hero_walk"))       { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_walk",       makeGaitClip(ensureSkel(), "Hero Walk",       kGaits[1], 1.25f / 1.5f,   0.0f, false)); return true; }
        if (is("builtin://anim/hero_walk_left"))  { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_walk_left",  makeGaitClip(ensureSkel(), "Hero Walk Left",  kGaits[1], 1.25f / 1.5f, -90.0f, false)); return true; }
        if (is("builtin://anim/hero_walk_right")) { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_walk_right", makeGaitClip(ensureSkel(), "Hero Walk Right", kGaits[1], 1.25f / 1.5f,  90.0f, false)); return true; }
        if (is("builtin://anim/hero_walk_back"))  { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_walk_back",  makeGaitClip(ensureSkel(), "Hero Walk Back",  kGaits[1], 1.25f / 1.5f,   0.0f, true));  return true; }
        if (is("builtin://anim/hero_run"))        { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_run",        makeGaitClip(ensureSkel(), "Hero Run",        kGaits[2], 2.75f / 4.4f,   0.0f, false)); return true; }
        if (is("builtin://anim/hero_sprint"))     { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_sprint",     makeGaitClip(ensureSkel(), "Hero Sprint",     kGaits[3], 3.75f / 7.5f,   0.0f, false)); return true; }
        if (is("builtin://anim/hero_turn"))       { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_turn",       makeGaitClip(ensureSkel(), "Hero Turn",       kGaits[0], 0.75f,          0.0f, false)); return true; }
        if (is("builtin://anim/hero_jump_rise"))  { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_jump_rise",  makeJumpClip(ensureSkel(), "Hero Jump Rise",  0.0f)); return true; }
        if (is("builtin://anim/hero_jump_fall"))  { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_jump_fall",  makeJumpClip(ensureSkel(), "Hero Jump Fall",  1.0f)); return true; }
        if (is("builtin://anim/hero_land"))       { if (!assets.animClip(id)) (void)assets.addAnimClip("builtin://anim/hero_land",       makeLandClip(ensureSkel())); return true; }
        return false;
    }

    void ensureHeroLocomotionClips(AssetDatabase& assets)
    {
        for (const char* p : { kCreatureIdle, "builtin://anim/hero_walk", "builtin://anim/hero_walk_left",
                               "builtin://anim/hero_walk_right", "builtin://anim/hero_walk_back",
                               "builtin://anim/hero_run", "builtin://anim/hero_sprint", "builtin://anim/hero_turn",
                               "builtin://anim/hero_jump_rise", "builtin://anim/hero_jump_fall", "builtin://anim/hero_land",
                               "builtin://anim/creature_guard", "builtin://anim/creature_swing_left",
                               "builtin://anim/creature_swing_right", "builtin://anim/creature_slam" })
        {
            const u64 id = AssetDatabase::idFromPath(p);
            if (!assets.animClip(id)) (void)loadBuiltinCreature(assets, id);
        }
    }

    // T22.4: post-graph grounding & Foot IK for Hero characters (runs right after Stage 1 evaluates HeroLocomotion.achanimgraph).
    void applyHeroGrounding(const Scene& scene, ecs::EntityId meshEntity, const SkeletonAsset& skel, f32 dt, anim::Pose& pose)
    {
        const ecs::EntityId root = scene.parentOf(meshEntity);
        if (!scene.isValid(root)) return;
        auto& reg = const_cast<Scene&>(scene).registry();
        auto* hero = reg.tryGet<HeroComponent>(root);
        const auto* cc = reg.tryGet<CharacterControllerComponent>(root);
        if (!hero || !cc) return;
        const Rig& rig = rigOf(skel);
        if (!rig.valid) return;

        HeroComponent::Runtime& r = hero->run;
        const TransformComponent& tr = const_cast<Scene&>(scene).transform(root);
        const f32 yaw = r.yaw;
        const f32 air = smooth(r.air);
        const f32 m   = r.moving;

        const auto toRoot  = [&](const DVec3& w) { return tr.rotation.conjugate().rotate((w - tr.position).toFloat()); };
        const auto toWorld = [&](const Vec3& p) { return tr.position + DVec3(tr.rotation.rotate(p)); };
        const auto rot     = [&](i32 b) -> Quat& { return pose.rotations[static_cast<usize>(b)]; };

        // Dynamic turning bank, acceleration lean, and landing squash on top of the graph's base pose
        const f32 bank = std::clamp(std::atan(r.speed * r.turn / 9.81f) / kDeg * 0.55f, -20.0f, 20.0f) * hero->lean;
        const f32 pushLean = (std::clamp(r.push * 1.1f, -10.0f, 12.0f) + std::clamp(-r.climb * 1.2f, -5.0f, 5.0f)) * hero->lean;
        if (std::abs(bank) > 0.05f || std::abs(pushLean) > 0.05f)
        {
            rot(rig.hips)   = (rolled(-bank * m) * pitched(pushLean * 0.35f * m) * rot(rig.hips)).normalized();
            rot(rig.spine1) = (pitched(pushLean * 0.30f * m) * rot(rig.spine1)).normalized();
            rot(rig.head)   = (yawed(std::clamp(r.turn * 6.0f, -22.0f, 22.0f) * m) * rolled(bank * 0.35f * m) * rot(rig.head)).normalized();
        }
        for (usize i = 0; i < rig.tail.size(); ++i)
        {
            const f32 u = static_cast<f32>(i) / 7.0f;
            const f32 tailYaw   = std::clamp((r.turn - r.tailTurn) * -7.0f - r.tailTurn * 3.0f, -16.0f, 16.0f);
            const f32 tailPitch = r.squash * 60.0f * u;
            if (std::abs(tailYaw) > 0.05f || std::abs(tailPitch) > 0.05f)
                rot(rig.tail[i]) = (yawed(tailYaw) * pitched(tailPitch) * rot(rig.tail[i])).normalized();
        }

        // Read foot contact & pitch curves evaluated by the animation graph
        f32 contact[2] = {
            anim::findCurveValue(pose.curves, "FootContactR", 1.0f - air),
            anim::findCurveValue(pose.curves, "FootContactL", 1.0f - air)
        };
        f32 footPitch[2] = {
            anim::findCurveValue(pose.curves, "FootPitchR", 0.0f),
            anim::findCurveValue(pose.curves, "FootPitchL", 0.0f)
        };

        // Measure current ankle positions from the graph pose
        thread_local std::vector<Mat4> model;
        anim::computeModelMatrices(skel, pose, model);
        Vec3 ankles[2] = {
            model[static_cast<usize>(rig.side[0].foot)].getTranslation(),
            model[static_cast<usize>(rig.side[1].foot)].getTranslation()
        };

        Quat tilt[2]{ Quat::identity(), Quat::identity() };
        f32 lowest = 1e9f;
        for (i32 k = 0; k < 2; ++k)
        {
            const Rig::Side& s = rig.side[k];
            HeroComponent::Foot& f = r.feet[k];
            const f32 c = contact[k] * (1.0f - air);
            const bool stands = c > 0.5f && air < 0.5f;

            // Lock the planted foot's ground contact point (heel or ball) in world space so stance never slides
            Vec3 ankle = ankles[k];
            const bool heel = footPitch[k] < 0.0f;
            const Vec3 pivot = heel ? Vec3{ 0.0f, -s.ankle.y, -0.045f } : Vec3{ 0.0f, -s.ankle.y, s.ball.z - s.ankle.z };
            const Vec3 contactLocal = ankle + (yawed(f.turned / kDeg) * pitched(footPitch[k])).rotate(pivot);
            const Vec3 nominal{ contactLocal.x, 0.0f, contactLocal.z };
            if (stands)
            {
                if (!f.planted || dt <= 0.0f || f.heel != heel)
                {
                    f.planted = true;
                    f.heel    = heel;
                    f.place   = toWorld(nominal + f.offset);
                    f.yaw     = yaw + f.turned;
                }
                f.turned = std::clamp(wrapAngle(f.yaw - yaw), -0.7f, 0.7f);
                if (m < 0.35f) f.turned *= 1.0f - follow(5.0f, dt);
                f.yaw    = yaw + f.turned;
                f.offset = toRoot(f.place) - nominal;
                f.offset.y = 0.0f;
                if (const f32 off = f.offset.length(); off > 0.22f) { f.offset = f.offset * (0.22f / off); f.place = toWorld(nominal + f.offset); }
                if (m < 0.35f) { f.offset = f.offset * (1.0f - follow(5.0f, dt)); f.place = toWorld(nominal + f.offset); }
            }
            else
            {
                f.planted = false;
                f.heel    = heel;
                f.offset  = f.offset * (1.0f - follow(9.0f, dt));
                f.turned *= 1.0f - follow(12.0f, dt);
            }
            ankle.x += f.offset.x;
            ankle.z += f.offset.z;

            // Ground height & surface normal under this foot
            f32 wanted = 0.0f;
            Vec3 normal{ 0, 1, 0 };
            if (hero->footIk && !r.flying)
            {
                f32 h = 0.0f;
                const DVec3 under = toWorld({ ankle.x, 0.0f, ankle.z + 0.04f });
                if (groundAt(scene, under, 0.45f, root, h, normal))
                    wanted = std::clamp(h - static_cast<f32>(tr.position.y), -0.40f, 0.40f);
                else
                    normal = { 0, 1, 0 };
            }
            f.ground = mix(f.ground, wanted, follow(c > 0.5f ? 26.0f : 12.0f, dt));
            f.normal = mix(f.normal, tr.rotation.conjugate().rotate(normal), follow(14.0f, dt)).normalized();
            ankle.y += f.ground * (1.0f - air);
            const Vec3 axis = Vec3::cross({ 0, 1, 0 }, f.normal);
            if (const f32 len = axis.length(); len > 1e-3f)
                tilt[k] = Quat::fromAxisAngle(axis / len, (std::min)(std::asin((std::min)(len, 1.0f)), 32.0f * kDeg) * mix(0.35f, 1.0f, c) * (1.0f - air));
            lowest = (std::min)(lowest, f.ground);
            ankles[k]  = ankle;
            contact[k] = c;
        }

        // Hips: sink to ground & landing squash, clamp so standing legs never overextend
        Vec3& hips = pose.positions[static_cast<usize>(rig.hips)];
        const Vec3 hipsRest = skel.bones[static_cast<usize>(rig.hips)].restPosition;
        r.sink = mix(r.sink, std::clamp(lowest, -0.32f, 0.10f) * (1.0f - air), follow(12.0f, dt));
        hips.x += std::sin(bank * kDeg) * 0.32f * m;
        hips.y += r.sink + r.squash;

        const auto hipJoint = [&](i32 k) { return hips + rot(rig.hips).rotate(rig.side[k].hip - hipsRest); };
        f32 tooHigh = 0.0f;
        for (i32 k = 0; k < 2; ++k)
        {
            const Vec3 j = hipJoint(k), d = ankles[k] - j;
            const f32 flat = d.x * d.x + d.z * d.z, reach = rig.legLength * 0.992f;
            const f32 highest = ankles[k].y + std::sqrt((std::max)(reach * reach - flat, 0.0f));
            tooHigh = (std::max)(tooHigh, (j.y - highest) * contact[k]);
        }
        hips.y -= std::clamp(tooHigh, 0.0f, 0.22f);
        r.overreach = (std::max)(0.0f, tooHigh - 0.22f);

        // Two-bone leg IK onto grounded ankles
        for (i32 k = 0; k < 2; ++k)
        {
            const Rig::Side& s = rig.side[k];
            const Vec3 joint = hipJoint(k);
            if (hero->footIk && air < 0.95f)
            {
                (void)anim::solveTwoBoneIK(skel, pose, s.thigh, s.shin, s.foot, ankles[k], joint + Vec3{ s.hip.x * 0.5f, -0.2f, 1.6f }, 1.0f - air);
                const Quat want = tilt[k] * yawed(r.feet[k].turned / kDeg) * pitched(footPitch[k]);
                const Quat solvedFoot = (modelRotation(skel, pose, s.shin).conjugate() * want).normalized();
                rot(s.foot) = Quat::slerp(rot(s.foot), solvedFoot, 1.0f - air);
            }
            r.feet[k].heel = footPitch[k] < 0.0f;
            const Quat footW = tilt[k] * yawed(r.feet[k].turned / kDeg) * pitched(footPitch[k]);
            const Vec3 pivot = r.feet[k].heel ? Vec3{ 0.0f, -s.ankle.y, -0.045f } : Vec3{ 0.0f, -s.ankle.y, s.ball.z - s.ankle.z };
            r.feet[k].touch   = toWorld(ankles[k] + footW.rotate(pivot));
            r.feet[k].contact = contact[k];
        }
    }

    ecs::EntityId spawnHero(Scene& scene, AssetDatabase& assets, const DVec3& position, f32 yawDegrees, bool cape)
    {
        const ecs::EntityId root = spawnCreature(scene, assets, {}, yawDegrees, false, cape);
        scene.transform(root).position = position;
        auto& reg = scene.registry();
        if (auto* n = reg.tryGet<NameComponent>(root)) n->name = "Hero";
        auto& cc = reg.emplace<CharacterControllerComponent>(root);
        cc.radius           = 0.30f;
        cc.height           = 1.65f;
        cc.stepOffset       = 0.38f;
        cc.walkSpeed        = 1.6f;
        cc.moveSpeed        = 4.4f;
        cc.sprintMultiplier = 1.65f;
        cc.jumpSpeed        = 6.2f;
        cc.gravity          = -18.0f;
        cc.acceleration     = 7.0f;
        cc.turnSpeedDegrees = 620.0f;
        cc.yaw              = yawDegrees * kDeg;
        reg.emplace<HeroComponent>(root);

        // T22.4: assign the Hero locomotion animation graph asset so the owner can edit it without code.
        const u64 heroGraphId = anim::ensureHeroLocomotionGraph(assets);
        for (const ecs::EntityId part : scene.childrenOf(root))
        {
            if (auto* sk = reg.tryGet<SkinnedMeshComponent>(part))
            {
                sk->animGraph.id = heroGraphId;
                sk->useAnimGraph = true;
            }
        }
        return root;
    }

    ecs::EntityId findPlayerHero(const Scene& scene)
    {
        ecs::EntityId found = ecs::kNullEntity;
        const_cast<Scene&>(scene).registry().each<HeroComponent, CharacterControllerComponent>([&](ecs::EntityId e, HeroComponent&, CharacterControllerComponent& cc) {
            if (found == ecs::kNullEntity && cc.enablePlayerInput && (scene.localPlayer() < 0 || cc.player == scene.localPlayer())) found = e;
        });
        return found;
    }

    void updateHeroes(Scene& scene, const AssetDatabase& assets, f32 dt, const Vec3& lookDirection, bool simulated)
    {
        auto& reg = scene.registry();
        const u64 defaultHeroGraphId = AssetDatabase::idFromPath(anim::kHeroLocomotionGraphPath);
        if (!assets.animGraph(defaultHeroGraphId))
            (void)anim::ensureHeroLocomotionGraph(const_cast<AssetDatabase&>(assets));

        reg.each<HeroComponent, CharacterControllerComponent>([&](ecs::EntityId e, HeroComponent& hero, CharacterControllerComponent& cc) {
            TransformComponent& tr = scene.transform(e);
            HeroComponent::Runtime& r = hero.run;
            const bool standing = cc.grounded || !simulated;
            const f32 stepDt = cc.hold > 0.0f ? 0.0f : dt;
            const f32 yaw = std::atan2(tr.rotation.rotate({ 0, 0, 1 }).x, tr.rotation.rotate({ 0, 0, 1 }).z);
            if (!r.started)
            {
                r = {};
                r.started  = true;
                r.position = tr.position;
                r.yaw      = yaw;
            }

            // ---- movement telemetry -> parameters for the Hero's .achanimgraph ----
            const Vec3 moved = (tr.position - r.position).toFloat();
            const f32 inv = stepDt > 1e-5f ? 1.0f / stepDt : 0.0f;
            f32 travelled = std::sqrt(moved.x * moved.x + moved.z * moved.z);
            if (travelled > 2.0f) { travelled = 0.0f; r.feet[0].planted = r.feet[1].planted = false; }
            const f32 speedNow = travelled * inv, turnNow = wrapAngle(yaw - r.yaw) * inv;
            if (stepDt > 1e-5f)
            {
                const f32 before = r.speed;
                r.speed    = mix(r.speed, speedNow, follow(14.0f, stepDt));
                r.turn     = mix(r.turn, std::clamp(turnNow, -9.0f, 9.0f), follow(9.0f, stepDt));
                r.push     = mix(r.push, std::clamp((r.speed - before) * inv, -14.0f, 14.0f), follow(6.0f, stepDt));
                r.climb    = mix(r.climb, std::clamp(moved.y * inv, -6.0f, 6.0f), follow(8.0f, stepDt));
                r.airTime  = standing ? 0.0f : r.airTime + stepDt;
                const bool flying = !standing && (r.airTime > 0.10f || cc.velocity.y > 1.5f);
                if (!flying && r.flying) r.squashSpeed -= std::clamp(-r.fall, 0.0f, 12.0f) * 0.20f;
                r.flying   = flying;
                r.fall     = cc.velocity.y;
                r.air      = mix(r.air, flying ? 1.0f : 0.0f, follow(flying ? 14.0f : 18.0f, stepDt));
                r.squashSpeed += (-260.0f * r.squash - 24.0f * r.squashSpeed) * (std::min)(stepDt, 0.033f);
                r.squash   = std::clamp(r.squash + r.squashSpeed * (std::min)(stepDt, 0.033f), -0.26f, 0.05f);
                r.tailTurn = mix(r.tailTurn, r.turn, follow(3.5f, stepDt));
            }
            r.position = tr.position;
            r.yaw      = yaw;
            r.time    += stepDt;

            const f32 spin  = std::abs(r.turn) * 0.16f * (1.0f - smooth(r.speed / 0.8f));
            const f32 pace  = (std::max)(r.speed, spin);
            const f32 going = smooth((pace - 0.08f) / 0.5f);
            r.moving = mix(r.moving, going, follow(going > r.moving ? 14.0f : 7.0f, stepDt));

            if (stepDt > 1e-5f)
            {
                const Vec3 went = tr.rotation.conjugate().rotate(moved);
                const bool steps = cc.facing && travelled * inv > 0.25f;
                f32 way = steps ? std::atan2(went.x, went.z) : 0.0f;
                const bool backwards = steps && std::abs(way) > (r.back > 0.5f ? 1.45f : 1.75f);
                if (backwards) way = wrapAngle(way + kPi);
                r.way  = mix(r.way, way, follow(10.0f, stepDt));
                r.back = backwards ? 1.0f : 0.0f;
                if (!cc.facing && std::abs(r.way) < 1e-3f) r.way = 0.0f;
            }

            // Head look direction
            Vec3 look = tr.rotation.conjugate().rotate(lookDirection);
            const f32 side = std::atan2(look.x, look.z), away = smooth((std::abs(side) - 1.2f) / 0.7f);
            look = mix(look.normalized(), Vec3{ 0, 0, 1 }, away);
            r.look = mix(r.look, look, follow(5.0f, dt));

            // Push parameters to the Hero's animation graph using cached parameter handles (zero string lookup per frame!)
            const f32 strafe  = std::sin(r.way) * (r.back > 0.5f ? -1.0f : 1.0f);
            const f32 forward = std::cos(r.way) * (r.back > 0.5f ? -1.0f : 1.0f);
            const f32 fallRat = sat(-r.fall / 7.0f);

            static constexpr const char* kParamNames[8] = {
                "speed", "strafe", "forward", "absTurn", "grounded", "airTime", "verticalSpeed", "fallRatio"
            };
            const f32 paramVals[8] = {
                r.speed, strafe, forward, std::abs(r.turn), standing ? 1.0f : 0.0f, r.airTime, cc.velocity.y, fallRat
            };

            bool pushedPrimary = false;
            for (const ecs::EntityId part : scene.childrenOf(e))
            {
                auto* sk = reg.tryGet<SkinnedMeshComponent>(part);
                if (!sk || !assets.skeleton(sk->skeleton.id)) continue;
                sk->givenPose.reset();
                if (!sk->animGraph.isValid())
                {
                    sk->animGraph.id = defaultHeroGraphId;
                    sk->useAnimGraph = true;
                }
                if (!pushedPrimary && sk->useAnimGraph)
                {
                    for (usize pi = 0; pi < 8; ++pi)
                    {
                        anim::AnimParamHandle h{ r.paramSlots[pi].graphId, r.paramSlots[pi].rev, r.paramSlots[pi].idx };
                        anim::setEntityAnimParamFast(*sk, assets, h, kParamNames[pi], paramVals[pi]);
                        r.paramSlots[pi] = { h.graphId, h.graphRevision, h.index };
                    }
                    pushedPrimary = true;
                }
                sk->lookAtEnabled = true;
                sk->lookAtTarget  = Vec3{ 0, 1.5f, 0 } + r.look * 6.0f;
                sk->lookAtWeight  = mix(0.75f, 0.40f, r.moving) * (1.0f - 0.6f * r.air);
            }
            r.pose.reset();
        });
    }

    void driveHeroDemo(Scene& scene, ecs::EntityId entity, f64 time)
    {
        auto* cc = scene.isValid(entity) ? scene.registry().tryGet<CharacterControllerComponent>(entity) : nullptr;
        if (!cc) return;
        const f32 t = static_cast<f32>(std::fmod(time, 30.0));
        // seconds until, heading in degrees at its start and end, speed
        struct Leg { f32 until, from, to, speed; bool jump; };
        static constexpr Leg kLegs[] = {
            { 1.5f, 0, 0, 0.0f, false },     { 5.0f, 0, 0, 1.6f, false },      { 9.0f, 0, 70, 4.4f, false },    { 9.05f, 70, 70, 4.4f, true },   { 12.0f, 70, 160, 4.4f, false },
            { 16.0f, 160, 180, 7.3f, false }, { 16.05f, 180, 180, 7.3f, true }, { 18.0f, 180, 200, 7.3f, false }, { 19.5f, 200, 200, 0.0f, false }, { 23.0f, 20, 90, 1.6f, false },
            { 27.0f, 90, 360, 4.4f, false },  { 30.0f, 360, 360, 0.0f, false },
        };
        f32 start = 0.0f;
        for (const Leg& l : kLegs)
        {
            if (t < l.until)
            {
                const f32 heading = (mix(l.from, l.to, (t - start) / (l.until - start)) + scene.registry().get<HeroComponent>(entity).demoHeading) * kDeg;
                cc->aiMove = l.speed > 0.0f ? Vec3{ std::sin(heading), 0.0f, std::cos(heading) } * l.speed : Vec3{};
                cc->aiJump = l.jump;
                return;
            }
            start = l.until;
        }
    }

    // ---- camera ----------------------------------------------------------------------------
    void HeroCamera::look(f32 dx, f32 dy, f32 perPixel)
    {
        if (dx == 0.0f && dy == 0.0f) return;
        yaw   = wrapAngle(yaw + dx * perPixel);
        pitch = std::clamp(pitch - dy * perPixel, -1.25f, 0.75f);
        m_untouched = 0.0f;
    }

    void HeroCamera::zoom(f32 steps) { distance = std::clamp(distance * std::pow(0.9f, steps), 1.6f, 9.0f); }

    void HeroCamera::reset(Scene& scene, ecs::EntityId hero)
    {
        m_started = false;
        const Vec3 ahead = scene.transform(hero).rotation.rotate({ 0, 0, 1 });
        yaw = std::atan2(ahead.x, ahead.z);
        update(scene, hero, 0.0f);
    }

    void HeroCamera::update(Scene& scene, ecs::EntityId hero, f32 dt)
    {
        if (!scene.isValid(hero)) return;
        const TransformComponent& tr = scene.transform(hero);
        const auto* h = const_cast<Scene&>(scene).registry().tryGet<HeroComponent>(hero);
        const f32 speed = h ? h->run.speed : 0.0f;
        const DVec3 head = tr.position + DVec3(Vec3{ 0, 1.42f, 0 });
        if (!m_started) { m_pivot = head; m_arm = distance; m_lift = 0.0f; m_untouched = 0.0f; }
        const Vec3 behind = (head - m_pivot).toFloat();
        const f32 across = follow(13.0f, dt), upwards = follow(7.0f, dt);
        m_pivot += DVec3(Vec3{ behind.x * across, behind.y * upwards, behind.z * across });

        // T21.6: with something to look at it stays behind the hero, with both in the picture.
        m_untouched += dt;
        if (h && scene.isValid(h->run.lock))
        {
            const Vec3 to = (scene.transform(h->run.lock).position + DVec3(Vec3{ 0, 1.0f, 0 }) - head).toFloat();
            const f32 flat = std::sqrt(to.x * to.x + to.z * to.z);
            if (flat > 0.3f)
            {
                yaw   = wrapAngle(yaw + wrapAngle(std::atan2(to.x, to.z) - yaw) * follow(6.0f, dt));
                pitch = mix(pitch, std::clamp(std::atan2(to.y, flat) * 0.6f - 0.20f, -0.9f, 0.4f), follow(4.0f, dt));
            }
            m_untouched = 0.0f;
        }
        // Left alone, it slowly comes round behind a running hero.
        if (m_untouched > 1.4f && speed > 0.8f)
        {
            const Vec3 ahead = tr.rotation.rotate({ 0, 0, 1 });
            const f32 turn = wrapAngle(std::atan2(ahead.x, ahead.z) - yaw);
            yaw   = wrapAngle(yaw + std::sin(turn * 0.5f) * 1.9f * smooth((speed - 0.8f) / 3.0f) * dt);
            pitch = mix(pitch, -0.16f, follow(0.5f, dt));
        }
        forward = { std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw) };
        const Vec3 right = Vec3::cross({ 0, 1, 0 }, forward).normalized(), up = Vec3::cross(forward, right);
        const f32 sprint = smooth((speed - 4.8f) / 2.2f);

        // The arm: five rays, the size of the near plane apart. In at once, out slowly.
        const DVec3 shoulder = m_pivot + DVec3(right * (0.11f * distance));
        const Vec3 from = shoulder.toFloat();
        const f32 wanted = distance * (1.0f + 0.10f * sprint);
        f32 clear = wanted;
        for (const Vec2& c : { Vec2{ 0, 0 }, Vec2{ 1, 1 }, Vec2{ -1, 1 }, Vec2{ 1, -1 }, Vec2{ -1, -1 } })
        {
            physics::RayHit hit{};
            const Vec3 corner = (right * c.x + up * c.y) * 0.16f;
            if (physics::SimPhysics::raycast(scene, from, corner - forward * wanted, (corner - forward * wanted).length(), hit, hero)) clear = (std::min)(clear, hit.distance - 0.12f);
        }
        clear = (std::max)(clear, 0.35f);
        m_arm = clear < m_arm ? clear : mix(m_arm, clear, follow(4.0f, dt));
        if (!m_started) m_arm = clear;
        position = shoulder - DVec3(forward * m_arm);

        // Never below the ground.
        f32 ground = 0.0f, lift = 0.0f;
        Vec3 n{};
        if (groundFor(scene, position, ground, n) || (ground = 0.0f, true)) lift = (std::max)(0.0f, ground + 0.28f - static_cast<f32>(position.y));
        m_lift = lift > m_lift || !m_started ? lift : mix(m_lift, lift, follow(5.0f, dt));
        position.y += m_lift;
        fovDegrees = mix(m_started ? fovDegrees : 55.0f, 55.0f + 9.0f * sprint, follow(4.0f, dt));
        m_started = true;
    }

    // ---- self-test -------------------------------------------------------------------------
    std::string checkHero(AssetDatabase& assets)
    {
        Scene scene;
        const ecs::EntityId hero = spawnHero(scene, assets, {}, 0.0f, false);
        auto& cc = scene.registry().get<CharacterControllerComponent>(hero);
        cc.enablePlayerInput = false;
        physics::SimPhysics physics;
        constexpr f32 dt = 1.0f / 60.0f;
        for (const f32 speed : { 1.6f, 4.4f, 7.3f })
        {
            f32 slide = 0.0f, over = 0.0f;
            u32 stood = 0;
            DVec3 last[2]{};
            bool had[2]{}, heel[2]{};
            for (u32 i = 0; i < 300; ++i)
            {
                cc.aiMove = Vec3{ std::sin(i * 0.006f), 0.0f, std::cos(i * 0.006f) } * speed;
                physics.step(scene, dt);
                updateHeroes(scene, assets, dt, { 0, 0, 1 });
                anim::updateSceneAnimations(scene, assets, dt, true);
                const HeroComponent::Runtime& r = scene.registry().get<HeroComponent>(hero).run;
                over = (std::max)(over, r.overreach);
                for (u32 k = 0; k < 2; ++k)
                {
                    const bool stands = r.feet[k].planted && r.feet[k].contact > 0.9f;
                    if (stands && had[k] && heel[k] == r.feet[k].heel && i > 90) { slide += (r.feet[k].touch - last[k]).toFloat().length(); ++stood; }
                    had[k]  = stands;
                    last[k] = r.feet[k].touch;
                    heel[k] = r.feet[k].heel;
                }
            }
            const f32 real = scene.registry().get<HeroComponent>(hero).run.speed;
            if (std::abs(real - speed) > speed * 0.08f) return std::format("asked for {:.1f} m/s, walks {:.2f}", speed, real);
            if (stood < 40) return std::format("at {:.1f} m/s its feet hardly touch the ground ({} frames)", speed, stood);
            const f32 perStep = slide / static_cast<f32>(stood) / dt;  // m/s over the ground while standing
            if (perStep > 0.06f * speed + 0.02f) return std::format("at {:.1f} m/s standing feet slide with {:.3f} m/s", speed, perStep);
            if (over > 0.0f) return std::format("at {:.1f} m/s a leg is {:.3f} m too short", speed, over);
        }
        cc.aiMove = {};
        cc.aiJump = true;
        f32 top = 0.0f;
        for (u32 i = 0; i < 120; ++i)
        {
            physics.step(scene, dt);
            cc.aiJump = false;
            updateHeroes(scene, assets, dt, { 0, 0, 1 });
            anim::updateSceneAnimations(scene, assets, dt, true);
            top = (std::max)(top, static_cast<f32>(scene.transform(hero).position.y));
        }
        if (top < 0.6f || !cc.grounded || scene.registry().get<HeroComponent>(hero).run.air > 0.05f) return std::format("the jump went {:.2f} m high and {}", top, cc.grounded ? "landed" : "never landed");

        // A wall right behind it: the camera has to stay in front.
        const ecs::EntityId wall = scene.createEntity("Wall");
        scene.transform(wall).position = scene.transform(hero).position + DVec3(Vec3{ 0, 1.5f, 0 } - scene.transform(hero).rotation.rotate({ 0, 0, 1 }) * 1.5f);
        scene.transform(wall).rotation = scene.transform(hero).rotation;
        scene.registry().emplace<ColliderComponent>(wall).halfExtents = { 4.0f, 3.0f, 0.2f };
        HeroCamera camera;
        camera.reset(scene, hero);
        const f32 back = Vec3::dot((scene.transform(hero).position - camera.position).toFloat(), scene.transform(hero).rotation.rotate({ 0, 0, 1 }));
        if (back > 1.31f) return std::format("the camera is {:.2f} m behind it, in the wall at 1.3 m", back);
        return {};
    }
}
