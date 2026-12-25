#include <Acheron/World/FighterClips.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Morph.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <span>

namespace acheron::world
{
    using namespace content;

    namespace
    {

        // Append a lathe ring section along +Y (radius r0 at y0 to r1 at y1).
        void appendLatheSegment(MeshData& m, f32 y0, f32 y1, f32 r0, f32 r1, u32 segs, f32 v0, f32 v1)
        {
            const u32 base = static_cast<u32>(m.vertices.size());
            const f32 dy = y1 - y0;
            const f32 dr = r0 - r1;
            const f32 invSlope = 1.0f / std::sqrt(dy * dy + dr * dr + 1e-8f);
            const f32 nY = dr * invSlope;
            const f32 nR = dy * invSlope;

            for (u32 i = 0; i <= segs; ++i)
            {
                const f32 u = static_cast<f32>(i) / static_cast<f32>(segs);
                const f32 a = u * kTwoPi;
                const f32 ca = std::cos(a), sa = std::sin(a);
                const Vec3 n = Vec3{ ca * nR, nY, sa * nR }.normalized();
                Vertex vA{};
                vA.position = { ca * r0, y0, sa * r0 };
                vA.normal   = n;
                vA.uv       = { u, v0 };
                Vertex vB{};
                vB.position = { ca * r1, y1, sa * r1 };
                vB.normal   = n;
                vB.uv       = { u, v1 };
                m.vertices.push_back(vA);
                m.vertices.push_back(vB);
            }
            for (u32 i = 0; i < segs; ++i)
            {
                const u32 i0 = base + i * 2;
                m.indices.insert(m.indices.end(), { i0, i0 + 1, i0 + 3, i0, i0 + 3, i0 + 2 });
            }
        }

        // Append a transformed box primitive (for ornate staff prongs and collar flanges).
        void appendBox(MeshData& m, const Vec3& center, const Vec3& halfSize, const Quat& rot = Quat::identity())
        {
            const Vec3 normals[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
            for (const Vec3& ln : normals)
            {
                const Vec3 up = std::fabs(ln.y) > 0.5f ? Vec3{ 0, 0, 1 } : Vec3{ 0, 1, 0 };
                const Vec3 u = Vec3::cross(up, ln), v = Vec3::cross(ln, u);
                const u32 base = static_cast<u32>(m.vertices.size());
                const f32 c[4][2] = { { -1, -1 }, { -1, 1 }, { 1, 1 }, { 1, -1 } };
                const Vec3 wn = rot.rotate(ln).normalized();
                for (const auto& k : c)
                {
                    const Vec3 lp = ln + u * k[0] + v * k[1];
                    const Vec3 sp{ lp.x * halfSize.x, lp.y * halfSize.y, lp.z * halfSize.z };
                    Vertex vx{};
                    vx.position = center + rot.rotate(sp);
                    vx.normal   = wn;
                    vx.uv       = { k[0] * 0.5f + 0.5f, 0.5f - k[1] * 0.5f };
                    m.vertices.push_back(vx);
                }
                m.indices.insert(m.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
            }
        }

        // Procedural ornate combat staff: grip at origin, shaft along +Y from -0.78 m to +1.42 m.
        MeshData makeCombatStaffMesh()
        {
            MeshData m{};
            constexpr u32 kSegs = 16;
            struct Ring { f32 y, r; };
            const Ring profile[] = {
                { -0.82f, 0.004f }, { -0.74f, 0.026f }, { -0.66f, 0.032f }, { -0.60f, 0.021f },
                { -0.46f, 0.021f }, { -0.42f, 0.026f }, { -0.38f, 0.023f }, // lower grip collar
                {  0.14f, 0.023f }, {  0.18f, 0.027f }, {  0.22f, 0.022f }, // upper grip collar
                {  0.76f, 0.024f }, {  0.82f, 0.036f }, {  0.88f, 0.026f }, // ornate neck band
                {  1.00f, 0.030f }, {  1.08f, 0.056f }, {  1.14f, 0.044f }, { 1.18f, 0.018f } // finial cup
            };
            for (usize i = 0; i + 1 < std::size(profile); ++i)
            {
                const f32 v0 = (profile[i].y + 0.82f) * 0.5f;
                const f32 v1 = (profile[i + 1].y + 0.82f) * 0.5f;
                appendLatheSegment(m, profile[i].y, profile[i + 1].y, profile[i].r, profile[i + 1].r, kSegs, v0, v1);
            }

            // Four curved metallic dragon-claw prongs cradling the glowing core crystal
            for (int p = 0; p < 4; ++p)
            {
                const f32 a = static_cast<f32>(p) * (kPi * 0.5f);
                const Quat yaw = Quat::fromAxisAngle({ 0, 1, 0 }, a);
                // Lower outward flare
                appendBox(m, yaw.rotate({ 0.068f, 1.18f, 0.0f }), { 0.014f, 0.095f, 0.016f },
                          yaw * Quat::fromAxisAngle({ 0, 0, 1 }, -22.0f * kDegToRad));
                // Upper inward hook
                appendBox(m, yaw.rotate({ 0.072f, 1.36f, 0.0f }), { 0.012f, 0.105f, 0.014f },
                          yaw * Quat::fromAxisAngle({ 0, 0, 1 }, 20.0f * kDegToRad));
            }
            // Twin crescent cross-blades at the finial neck
            appendBox(m, { 0.0f, 1.07f, 0.0f }, { 0.145f, 0.016f, 0.022f });
            appendBox(m, { 0.0f, 1.07f, 0.0f }, { 0.022f, 0.016f, 0.145f });

            fixWindingToNormals(m);
            computeTangents(m);
            return m;
        }

        // Faceted glowing crystal core seated inside the staff finial prongs (y = 1.13..1.47 m).
        MeshData makeCombatStaffCoreMesh()
        {
            MeshData m{};
            constexpr u32 kSegs = 8;
            appendLatheSegment(m, 1.12f, 1.29f, 0.008f, 0.062f, kSegs, 0.0f, 0.5f);
            appendLatheSegment(m, 1.29f, 1.48f, 0.062f, 0.004f, kSegs, 0.5f, 1.0f);
            fixWindingToNormals(m);
            computeTangents(m);
            return m;
        }

        // Jagged faceted basalt rock shard for bouncing GPU mesh particles (radius ~0.5 m before particle scale).
        MeshData makeRockShardMesh()
        {
            MeshData m{};
            const f32 t = (1.0f + std::sqrt(5.0f)) * 0.5f;
            Vec3 baseVerts[12] = {
                { -1,  t,  0 }, {  1,  t,  0 }, { -1, -t,  0 }, {  1, -t,  0 },
                {  0, -1,  t }, {  0,  1,  t }, {  0, -1, -t }, {  0,  1, -t },
                {  t,  0, -1 }, {  t,  0,  1 }, { -t,  0, -1 }, { -t,  0,  1 }
            };
            // Deterministic irregular rock bevels (angular basalt chunk)
            const f32 radScale[12] = { 0.52f, 0.44f, 0.48f, 0.39f, 0.56f, 0.41f, 0.46f, 0.54f, 0.42f, 0.55f, 0.38f, 0.49f };
            for (u32 i = 0; i < 12; ++i)
            {
                Vec3 p = baseVerts[i].normalized() * radScale[i];
                p.y *= 0.78f;
                p.x *= 1.15f;
                baseVerts[i] = p;
            }
            const u32 tris[20][3] = {
                { 0, 11, 5 }, { 0, 5, 1 }, { 0, 1, 7 }, { 0, 7, 10 }, { 0, 10, 11 },
                { 1, 5, 9 }, { 5, 11, 4 }, { 11, 10, 2 }, { 10, 7, 6 }, { 7, 1, 8 },
                { 3, 9, 4 }, { 3, 4, 2 }, { 3, 2, 6 }, { 3, 6, 8 }, { 3, 8, 9 },
                { 4, 9, 5 }, { 2, 4, 11 }, { 6, 2, 10 }, { 8, 6, 7 }, { 9, 8, 1 }
            };
            for (const auto& f : tris)
            {
                const Vec3& a = baseVerts[f[0]];
                const Vec3& b = baseVerts[f[1]];
                const Vec3& c = baseVerts[f[2]];
                const Vec3 n = Vec3::cross(b - a, c - a).normalized();
                const u32 idx = static_cast<u32>(m.vertices.size());
                const Vec3 pts[3] = { a, b, c };
                const Vec2 uvs[3] = { { 0, 0 }, { 1, 0 }, { 0.5f, 1 } };
                for (u32 k = 0; k < 3; ++k)
                {
                    Vertex v{};
                    v.position = pts[k];
                    v.normal   = n;
                    v.uv       = uvs[k];
                    m.vertices.push_back(v);
                }
                m.indices.insert(m.indices.end(), { idx, idx + 1, idx + 2 });
            }
            fixWindingToNormals(m);
            computeTangents(m);
            return m;
        }

        // ---- moves ----------------------------------------------------------------------------------------------------
        // The closed right hand: along the hand, towards the thumb, out of the palm; in the space of its bone (rest rotations are identity).
        struct Fist { Vec3 along, thumb, palm, centre; };
        Fist rightFist(const SkeletonAsset& s)
        {
            const auto at = [&](const char* name) { Vec3 p{}; for (i32 b = s.findBone(name); b >= 0; b = s.bones[static_cast<usize>(b)].parentIndex) p += s.bones[static_cast<usize>(b)].restPosition; return p; };
            Fist f{};
            f.along = (at("HandR") - at("ForearmR")).normalized();
            const Vec3 down{ -0.68f, -0.72f, 0.0f };
            f.palm  = (down - f.along * Vec3::dot(down, f.along)).normalized();
            f.thumb = Vec3::cross(f.along, f.palm).normalized();
            if (f.thumb.z < 0.0f) f.thumb = -f.thumb;
            f.centre = f.along * 0.075f + f.palm * 0.030f;
            return f;
        }
        Vec3 mirrored(const Vec3& v) { return { -v.x, v.y, v.z }; }

        // Orthonormal axes that go to other ones.
        Quat axesTo(const Vec3& x0, const Vec3& y0, const Vec3& x1, const Vec3& y1)
        {
            const auto toward = [](const Vec3& a, const Vec3& b, const Vec3& spare) {
                const f32 d = std::clamp(Vec3::dot(a, b), -1.0f, 1.0f);
                if (d > 0.999999f) return Quat::identity();
                const Vec3 axis = d < -0.999f ? spare : Vec3::cross(a, b).normalized();
                return Quat::fromAxisAngle(axis, std::acos(d)); };
            const Quat first = toward(x0, x1, y0);
            const Vec3 y = first.rotate(y0);
            const f32 turn = std::atan2(Vec3::dot(Vec3::cross(y, y1), x1), Vec3::dot(y, y1));
            return (Quat::fromAxisAngle(x1, turn) * first).normalized();
        }

        // Where the staff is held (model space), where its head points, and what the back does: turned to its right, bent forwards, degrees.
        struct Key { f32 time; Vec3 grip, head; f32 turned, bent; f32 snarl; };
        constexpr Vec3 kGuardGrip{ 0.25f, 0.99f, 0.10f }, kGuardHead{ -0.38f, 0.46f, 0.80f };

        Vec3 curve(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, f32 t)
        {
            const f32 t2 = t * t, t3 = t2 * t;
            return (b * 2.0f + (c - a) * t + (a * 2.0f - b * 5.0f + c * 4.0f - d) * t2 + (b * 3.0f - a - c * 3.0f + d) * t3) * 0.5f;
        }

        Key sample(std::span<const Key> keys, f32 t)
        {
            usize i = 0;
            while (i + 2 < keys.size() && t > keys[i + 1].time) ++i;
            const Key &a = keys[i ? i - 1 : 0], &b = keys[i], &c = keys[i + 1], &d = keys[(std::min)(i + 2, keys.size() - 1)];
            const f32 u = std::clamp((t - b.time) / (c.time - b.time), 0.0f, 1.0f), s = u * u * (3.0f - 2.0f * u);
            const auto number = [&](f32 Key::* m) { return b.*m + (c.*m - b.*m) * s; };
            // Directions go round, not through the body.
            Vec3 head = curve(a.head, b.head, c.head, d.head, u);
            if (head.lengthSq() < 0.05f) head = Vec3::lerp(b.head, c.head, u);
            return { t, curve(a.grip, b.grip, c.grip, d.grip, u), head.normalized(), number(&Key::turned), number(&Key::bent), number(&Key::snarl) };
        }

        AnimClipAsset emptyClip(const SkeletonAsset& s, const char* name, f32 seconds, bool looping)
        {
            AnimClipAsset clip{};
            clip.name = name; clip.duration = seconds; clip.looping = looping;
            clip.tracks.resize(s.bones.size());
            for (usize b = 0; b < s.bones.size(); ++b) { clip.tracks[b].boneIndex = static_cast<i32>(b); clip.tracks[b].boneName = s.bones[b].name; }
            return clip;
        }
        void keep(AnimClipAsset& clip, const SkeletonAsset& s, const anim::Pose& pose, f32 t)
        {
            for (usize b = 0; b < s.bones.size(); ++b) clip.tracks[b].rotations.push_back({ t, pose.rotations[b].normalized() });
            if (const i32 h = s.findBone("Hips"); h >= 0) clip.tracks[static_cast<usize>(h)].positions.push_back({ t, pose.positions[static_cast<usize>(h)] });
        }
        void face(AnimClipAsset& clip, const char* morph, std::vector<KeyframeF32> keys) { clip.morphs.push_back({ morph, morphHash(morph), std::move(keys) }); }

        void closeHands(const SkeletonAsset& s, anim::Pose& pose)
        {
            const Fist fist = rightFist(s);
            const Vec3 curl = Vec3::cross(fist.along, fist.palm).normalized();
            for (i32 side = 0; side < 2; ++side)
                for (const char* finger : { "Index", "Middle", "Ring", "Little", "Thumb" })
                    for (i32 i = 1; i < 4; ++i)
                    {
                        const i32 b = s.findBone(std::format("{}{}{}", finger, i, side ? 'L' : 'R'));
                        if (b < 0) continue;
                        const bool thumb = finger[0] == 'T';
                        const Vec3 axis = side ? Vec3{ curl.x, -curl.y, -curl.z } : curl;  // of the mirrored turn
                        pose.rotations[static_cast<usize>(b)] = Quat::fromAxisAngle(axis, (thumb ? 22.0f : 62.0f + 8.0f * static_cast<f32>(i)) * kDegToRad);
                    }
        }

        // One frame of a move. `lies`: the way the hand points from the staff; stays close to that of the frame before.
        void poseStaff(const SkeletonAsset& s, const Key& k, Vec3& lies, bool first, anim::Pose& pose)
        {
            const Fist fist = rightFist(s);
            const auto bone = [&](const char* name) { return s.findBone(name); };
            const auto rot = [&](const char* name) -> Quat& { return pose.rotations[static_cast<usize>(bone(name))]; };
            const auto back = [&](f32 share, f32 bentShare) { return Quat::fromAxisAngle({ 0, 1, 0 }, k.turned * share * kDegToRad) * Quat::fromAxisAngle({ 1, 0, 0 }, k.bent * bentShare * kDegToRad); };
            pose.setRestPose(s);
            rot("Spine1") = back(0.28f, 0.34f);
            rot("Spine2") = back(0.34f, 0.33f);
            rot("Chest")  = back(0.38f, 0.33f);
            rot("Neck")   = Quat::fromAxisAngle({ 0, 1, 0 }, -k.turned * 0.40f * kDegToRad) * Quat::fromAxisAngle({ 1, 0, 0 }, -k.bent * 0.35f * kDegToRad);
            rot("Head")   = Quat::fromAxisAngle({ 0, 1, 0 }, -k.turned * 0.42f * kDegToRad) * Quat::fromAxisAngle({ 1, 0, 0 }, (-k.bent * 0.45f - 4.0f) * kDegToRad);
            closeHands(s, pose);

            const i32 clavicle = bone("ClavicleR"), upper = bone("UpperArmR"), fore = bone("ForearmR"), hand = bone("HandR");
            std::vector<Mat4> model;
            anim::computeModelMatrices(s, pose, model);
            const auto at = [&](i32 b) { return model[static_cast<usize>(b)].getTranslation(); };
            // The shoulder goes along with a far reach.
            const Vec3 reach = (k.grip - at(upper)).normalized();
            pose.rotations[static_cast<usize>(clavicle)] = Quat::fromAxisAngle({ 0, 0, 1 }, std::clamp(reach.y, 0.0f, 1.0f) * 24.0f * kDegToRad) * Quat::fromAxisAngle({ 0, 1, 0 }, -std::clamp(reach.z, -0.5f, 1.0f) * 14.0f * kDegToRad);
            anim::computeModelMatrices(s, pose, model);

            const Vec3 shoulder = at(upper);
            const f32 a = s.bones[static_cast<usize>(fore)].restPosition.length(), b = s.bones[static_cast<usize>(hand)].restPosition.length();
            const Vec3 pole = shoulder + Vec3{ 0.55f, -0.75f, -0.35f };
            const Vec3 before = first ? Vec3::cross(k.head, std::abs(k.head.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 0, 0, 1 }) : lies - k.head * Vec3::dot(lies, k.head);
            const Vec3 side = before.normalized(), other = Vec3::cross(k.head, side);
            const auto handTurn = [&](f32 r) { return axesTo(fist.thumb, fist.along, k.head, side * std::cos(r) + other * std::sin(r)); };
            // All ways to hold it: the one that bends the wrist least and keeps the elbow down wins.
            f32 best = 1e9f, chosen = 0.0f;
            for (i32 i = 0; i < 180; ++i)
            {
                const f32 r = static_cast<f32>(i) / 180.0f * kTwoPi;
                const Quat q = handTurn(r);
                const Vec3 wrist = k.grip - q.rotate(fist.centre), d = wrist - shoulder;
                const f32 far01 = (std::max)(d.length(), 1e-3f), dist = std::clamp(far01, std::abs(a - b) + 1e-3f, (a + b) * 0.999f);
                const Vec3 aim = d / far01;
                const f32 c = std::clamp((a * a + dist * dist - b * b) / (2.0f * a * dist), -1.0f, 1.0f);
                const Vec3 bend = ((pole - shoulder) - aim * Vec3::dot(pole - shoulder, aim)).normalized();
                const Vec3 elbow = shoulder + aim * (a * c) + bend * (a * std::sqrt(1.0f - c * c));
                const f32 wristBend = std::acos(std::clamp(Vec3::dot((wrist - elbow).normalized(), q.rotate(fist.along)), -1.0f, 1.0f));
                const f32 jump = first ? 0.0f : std::abs(std::remainder(r, kTwoPi));
                const f32 cost = wristBend * wristBend + (std::max)(far01 - dist, 0.0f) * 30.0f + jump * jump * 3.0f;
                if (cost < best) { best = cost; chosen = r; }
            }
            const f32 roll = first ? chosen : std::clamp(std::remainder(chosen, kTwoPi), -0.10f, 0.10f);  // a hand does not flip round a staff within a frame
            lies = side * std::cos(roll) + other * std::sin(roll);
            const Quat q = handTurn(roll);
            (void)anim::solveTwoBoneIK(s, pose, upper, fore, hand, k.grip - q.rotate(fist.centre), pole, 1.0f);
            const auto turnOf = [&](i32 x) { Quat m = Quat::identity(); for (; x >= 0; x = s.bones[static_cast<usize>(x)].parentIndex) m = pose.rotations[static_cast<usize>(x)] * m; return m; };
            pose.rotations[static_cast<usize>(hand)] = (turnOf(fore).conjugate() * q).normalized();

            // The left arm when its hand lets go: bent, away from the body, for balance.
            const f32 sweep = std::clamp(-k.turned / 45.0f, -1.0f, 1.0f);
            rot("UpperArmL") = Quat::fromAxisAngle({ 0, 1, 0 }, (18.0f + 30.0f * sweep) * kDegToRad) * Quat::fromAxisAngle({ 0, 0, 1 }, 14.0f * kDegToRad);
            rot("ForearmL")  = Quat::fromAxisAngle({ 0, 1, 0 }, 62.0f * kDegToRad);
        }

        AnimClipAsset makeMove(const SkeletonAsset& s, const char* name, f32 seconds, bool looping, std::span<const Key> keys, std::vector<AnimEvent> events)
        {
            AnimClipAsset clip = emptyClip(s, name, seconds, looping);
            const u32 frames = (std::max)(static_cast<u32>(std::ceil(seconds * 60.0f)), 2u);  // fast: a head moves 20 cm in 1/60 s
            Vec3 lies{};
            std::vector<KeyframeF32> snarl;
            for (u32 i = 0; i <= frames; ++i)
            {
                const f32 t = seconds * static_cast<f32>(i) / static_cast<f32>(frames);
                anim::Pose pose;
                const Key k = sample(keys, t);
                poseStaff(s, k, lies, i == 0, pose);
                keep(clip, s, pose, t);
                if (i % 6 == 0) snarl.push_back({ t, k.snarl });
            }
            face(clip, "Snarl", snarl);
            for (KeyframeF32& k : snarl) k.value = 0.5f + 0.5f * k.value;
            face(clip, "Frown", snarl);
            clip.events = std::move(events);
            return clip;
        }

        AnimClipAsset guardClip(const SkeletonAsset& s)
        {
            const Key keys[] = { { 0.0f, kGuardGrip, kGuardHead, 16, 12, 0.1f }, { 1.2f, kGuardGrip + Vec3{ 0, 0.012f, 0.004f }, kGuardHead + Vec3{ 0.02f, 0.03f, 0 }, 17, 11, 0.15f },
                                 { 2.4f, kGuardGrip, kGuardHead, 16, 12, 0.1f } };
            return makeMove(s, "Creature Guard", 2.4f, true, keys, {});
        }
        AnimClipAsset swingLeftClip(const SkeletonAsset& s)
        {
            const Key keys[] = {
                { 0.00f, kGuardGrip, kGuardHead, 16, 12, 0.3f }, { 0.17f, { 0.44f, 1.16f, -0.02f }, { 0.62f, 0.45f, -0.64f }, 44, 6, 0.6f },
                { 0.27f, { 0.47f, 1.12f, 0.18f }, { 0.97f, 0.12f, 0.12f }, 26, 10, 0.9f }, { 0.35f, { 0.28f, 1.08f, 0.40f }, { 0.52f, -0.06f, 0.85f }, 0, 15, 1.0f },
                { 0.43f, { 0.02f, 1.07f, 0.44f }, { -0.55f, -0.08f, 0.83f }, -24, 16, 1.0f }, { 0.51f, { -0.15f, 1.10f, 0.32f }, { -0.98f, 0.06f, 0.15f }, -40, 13, 0.8f },
                { 0.62f, { -0.19f, 1.13f, 0.25f }, { -0.90f, 0.22f, -0.30f }, -46, 11, 0.5f }, { 0.95f, kGuardGrip, kGuardHead, 16, 12, 0.2f } };
            return makeMove(s, "Creature Swing Left", 0.95f, false, keys, { { 0.20f, "swing", 1.0f }, { 0.25f, "hit_start", 1.0f }, { 0.50f, "hit_end", 1.0f }, { 0.52f, "chain", 1.0f } });
        }
        AnimClipAsset swingRightClip(const SkeletonAsset& s)
        {
            const Key keys[] = {
                { 0.00f, { -0.19f, 1.13f, 0.25f }, { -0.90f, 0.22f, -0.30f }, -46, 11, 0.5f }, { 0.13f, { -0.18f, 1.20f, 0.24f }, { -0.80f, 0.42f, -0.42f }, -50, 9, 0.7f },
                { 0.22f, { -0.10f, 1.18f, 0.36f }, { -0.95f, 0.18f, 0.25f }, -34, 12, 0.9f }, { 0.30f, { 0.10f, 1.12f, 0.46f }, { -0.45f, 0.00f, 0.89f }, -10, 15, 1.0f },
                { 0.38f, { 0.34f, 1.06f, 0.36f }, { 0.55f, -0.12f, 0.83f }, 16, 16, 1.0f }, { 0.46f, { 0.47f, 1.04f, 0.15f }, { 0.97f, -0.10f, 0.10f }, 38, 12, 0.8f },
                { 0.57f, { 0.46f, 1.05f, 0.02f }, { 0.88f, 0.02f, -0.45f }, 46, 10, 0.5f }, { 0.92f, kGuardGrip, kGuardHead, 16, 12, 0.2f } };
            return makeMove(s, "Creature Swing Right", 0.92f, false, keys, { { 0.16f, "swing", 1.0f }, { 0.20f, "hit_start", 1.0f }, { 0.45f, "hit_end", 1.0f }, { 0.48f, "chain", 1.0f } });
        }
        AnimClipAsset slamClip(const SkeletonAsset& s)
        {
            const Key keys[] = {
                { 0.00f, kGuardGrip, kGuardHead, 16, 12, 0.3f }, { 0.30f, { 0.26f, 1.50f, 0.10f }, { 0.12f, 0.72f, -0.62f }, 14, -10, 0.7f },
                { 0.50f, { 0.22f, 1.58f, 0.06f }, { 0.08f, 0.42f, -0.88f }, 12, -16, 1.0f }, { 0.58f, { 0.18f, 1.50f, 0.32f }, { 0.04f, 0.92f, 0.38f }, 8, 2, 1.0f },
                { 0.64f, { 0.12f, 1.20f, 0.52f }, { 0.00f, 0.10f, 0.99f }, 2, 24, 1.0f }, { 0.70f, { 0.10f, 0.92f, 0.50f }, { 0.00f, -0.50f, 0.87f }, 0, 38, 1.0f },
                { 0.95f, { 0.10f, 0.92f, 0.50f }, { 0.00f, -0.48f, 0.88f }, 0, 38, 0.8f }, { 1.40f, kGuardGrip, kGuardHead, 16, 12, 0.2f } };
            return makeMove(s, "Creature Slam", 1.40f, false, keys, { { 0.02f, "charge", 1.0f }, { 0.52f, "swing", 1.0f }, { 0.53f, "hit_start", 1.0f }, { 0.74f, "hit_end", 1.0f }, { 0.95f, "chain", 1.0f } });
        }
        AnimClipAsset hurtClip(const SkeletonAsset& s)
        {
            const Key keys[] = { { 0.00f, kGuardGrip, kGuardHead, 16, 12, 0.8f }, { 0.12f, { 0.30f, 0.96f, 0.02f }, { -0.10f, 0.72f, 0.68f }, 30, -14, 1.0f },
                                 { 0.24f, { 0.32f, 0.95f, 0.04f }, { -0.05f, 0.70f, 0.70f }, 28, -8, 1.0f }, { 0.55f, kGuardGrip, kGuardHead, 16, 12, 0.3f } };
            return makeMove(s, "Creature Hurt", 0.55f, false, keys, { { 0.42f, "chain", 1.0f } });
        }

        // Knees give way, then it drops on its side. All bones; the feet leave the gait to it.
        AnimClipAsset fallClip(const SkeletonAsset& s)
        {
            AnimClipAsset clip = emptyClip(s, "Creature Fall", 1.6f, false);
            struct Fall { f32 time, height, ahead, pitch, roll, thigh, shin, back, arms; };
            constexpr Fall keys[] = { { 0.0f, 0.86f, 0.0f, 4, 0, -4, 8, 8, 0 }, { 0.22f, 0.70f, -0.04f, -8, 4, -42, 74, 24, 0.2f }, { 0.50f, 0.42f, 0.02f, 8, 12, -58, 124, 34, 0.5f },
                                      { 0.80f, 0.26f, 0.08f, 24, 48, -44, 92, 18, 0.7f }, { 1.05f, 0.125f, 0.10f, 14, 86, -26, 46, 3, 1.0f }, { 1.20f, 0.140f, 0.10f, 14, 83, -25, 44, 4, 0.95f }, { 1.6f, 0.125f, 0.10f, 14, 87, -20, 34, 2, 1.0f } };
            const auto turn = [](const Vec3& axis, f32 degrees) { return Quat::fromAxisAngle(axis, degrees * kDegToRad); };
            for (u32 i = 0; i <= 48; ++i)
            {
                const f32 t = 1.6f * static_cast<f32>(i) / 48.0f;
                usize k = 0;
                while (k + 2 < std::size(keys) && t > keys[k + 1].time) ++k;
                const f32 u = std::clamp((t - keys[k].time) / (keys[k + 1].time - keys[k].time), 0.0f, 1.0f), e = u * u * (3.0f - 2.0f * u);
                const auto v = [&](f32 Fall::* m) { return keys[k].*m + (keys[k + 1].*m - keys[k].*m) * e; };
                anim::Pose pose;
                pose.setRestPose(s);
                const auto rot = [&](const std::string& name) -> Quat& { return pose.rotations[static_cast<usize>(s.findBone(name))]; };
                const f32 lies = v(&Fall::arms);
                pose.positions[static_cast<usize>(s.findBone("Hips"))] = { 0.10f * lies, v(&Fall::height), v(&Fall::ahead) };
                rot("Hips")   = turn({ 0, 0, 1 }, -v(&Fall::roll)) * turn({ 1, 0, 0 }, v(&Fall::pitch) * 0.35f);
                rot("Spine1") = turn({ 1, 0, 0 }, v(&Fall::back) * 0.5f);
                rot("Spine2") = turn({ 1, 0, 0 }, v(&Fall::back) * 0.5f);
                rot("Chest")  = turn({ 1, 0, 0 }, v(&Fall::back) * 0.5f) * turn({ 0, 1, 0 }, 14.0f * lies);
                rot("Neck")   = turn({ 1, 0, 0 }, 10.0f) * turn({ 0, 0, 1 }, -14.0f * lies);
                rot("Head")   = turn({ 1, 0, 0 }, 10.0f) * turn({ 0, 0, 1 }, -14.0f * lies);
                for (i32 side = 0; side < 2; ++side)
                {
                    const std::string tag = side ? "L" : "R";
                    const f32 sign = side ? -1.0f : 1.0f, own = side ? 1.25f : 0.7f;  // the upper leg lies in front of the lower one
                    rot("Thigh" + tag) = turn({ 1, 0, 0 }, v(&Fall::thigh) * own);
                    rot("Shin" + tag)  = turn({ 1, 0, 0 }, v(&Fall::shin) * own);
                    rot("Foot" + tag)  = turn({ 1, 0, 0 }, 24.0f * lies);
                    rot("UpperArm" + tag) = turn({ 0, 1, 0 }, -sign * (18.0f + (side ? 40.0f : 62.0f) * lies)) * turn({ 0, 0, 1 }, sign * (side ? -20.0f : 30.0f * lies));
                    rot("Forearm" + tag)  = turn({ 0, 1, 0 }, -sign * (30.0f + 24.0f * lies));
                }
                for (i32 b = 1; b <= 8; ++b) rot(std::format("Tail{}", b)) = turn({ 1, 0, 0 }, -6.0f * lies) * turn({ 0, 1, 0 }, 7.0f * lies);
                keep(clip, s, pose, t);
            }
            face(clip, "Blink L", { { 0.0f, 0.2f }, { 0.9f, 0.4f }, { 1.3f, 1.0f } });
            face(clip, "Blink R", { { 0.0f, 0.2f }, { 0.9f, 0.4f }, { 1.3f, 1.0f } });
            clip.events = { { 1.02f, "body_fall", 1.0f } };
            return clip;
        }
    }

    StaffGrip staffGrip()
    {
        const SkeletonAsset s = makeCreatureSkeleton();
        const Fist f = rightFist(s);
        StaffGrip g{};
        g.offset      = f.centre;
        g.rotation    = axesTo({ 0, 1, 0 }, { 1, 0, 0 }, f.thumb, (f.along + f.palm).normalized()).toEulerDegrees();
        g.secondPoint = { 0.0f, 0.40f, 0.0f };
        g.secondAxis  = mirrored(f.thumb);
        g.secondPalm  = mirrored(f.centre);
        return g;
    }

    bool loadFighterAsset(AssetDatabase& assets, u64 id)
    {
        const auto is = [&](const char* path) { return id == AssetDatabase::idFromPath(path); };
        const auto mesh = [&](const char* path, const char* name, MeshData (*make)()) { if (!is(path)) return false; if (!assets.mesh(id)) (void)assets.addMesh(path, name, make(), false); return true; };
        if (mesh(kStaffMesh, "Combat Staff", makeCombatStaffMesh) || mesh(kStaffCoreMesh, "Combat Staff Core", makeCombatStaffCoreMesh) || mesh(kRockShardMesh, "Combat Rock Shard", makeRockShardMesh)) return true;
        if (is(kStaffBronze) || is(kStaffCore))
        {
            if (assets.material(id)) return true;
            MaterialAsset m{};
            m.name = is(kStaffBronze) ? "Combat Staff Bronze" : "Combat Staff Core";
            if (is(kStaffBronze)) { m.baseColor = { 0.36f, 0.25f, 0.15f }; m.metallic = 0.88f; m.roughness = 0.26f; }
            else { m.baseColor = { 1.0f, 0.72f, 0.28f }; m.emissive = { 1.0f, 0.62f, 0.16f }; m.emissiveIntensity = 4.0f; m.roughness = 0.12f; }
            (void)assets.addMaterial(is(kStaffBronze) ? kStaffBronze : kStaffCore, std::move(m));
            return true;
        }
        struct Move { const char* path; AnimClipAsset (*make)(const SkeletonAsset&); };
        static constexpr Move kMoves[] = { { kGuardClip, guardClip }, { kSwingLeftClip, swingLeftClip }, { kSwingRightClip, swingRightClip }, { kSlamClip, slamClip }, { kHurtClip, hurtClip }, { kFallClip, fallClip } };
        for (const Move& m : kMoves)
        {
            if (!is(m.path)) continue;
            if (!assets.animClip(id)) (void)assets.addAnimClip(m.path, m.make(makeCreatureSkeleton()));
            return true;
        }
        return false;
    }

    std::string checkFighterClips(AssetDatabase& assets)
    {
        const MeshData staff = makeCombatStaffMesh(), core = makeCombatStaffCoreMesh(), shard = makeRockShardMesh();
        if (staff.indices.empty() || core.indices.empty()) return "the staff has no triangles";
        if (shard.vertices.size() != 60 || shard.indices.size() != 60) return "rock shard mesh invalid";
        const SkeletonAsset s = makeCreatureSkeleton();
        const StaffGrip g = staffGrip();
        const Mat4 inHand = Mat4::trs(g.offset, Quat::fromEulerDegrees(g.rotation), { 1, 1, 1 });
        const usize hand = static_cast<usize>(s.findBone("HandR"));
        ACH_LOG_INFO("SelfTest", "staff in the hand: offset [{:.4f}, {:.4f}, {:.4f}], rotation [{:.2f}, {:.2f}, {:.2f}]; second hand: axis [{:.4f}, {:.4f}, {:.4f}], palm [{:.4f}, {:.4f}, {:.4f}]", g.offset.x, g.offset.y, g.offset.z,
                     g.rotation.x, g.rotation.y, g.rotation.z, g.secondAxis.x, g.secondAxis.y, g.secondAxis.z, g.secondPalm.x, g.secondPalm.y, g.secondPalm.z);
        for (const char* path : { kGuardClip, kSwingLeftClip, kSwingRightClip, kSlamClip, kHurtClip, kFallClip })
        {
            const u64 id = AssetDatabase::idFromPath(path);
            if (!loadFighterAsset(assets, id)) return std::format("{} is not made", path);
            const AnimClipAsset& clip = *assets.animClip(id);
            const bool attack = path == kSwingLeftClip || path == kSwingRightClip || path == kSlamClip;
            f32 swept = 0.0f, fastest = 0.0f;
            Vec3 last{};
            for (u32 i = 0; i <= 120; ++i)
            {
                const f32 t = clip.duration * static_cast<f32>(i) / 120.0f, dt = clip.duration / 120.0f;
                anim::Pose pose;
                anim::sampleClip(s, clip, clip.looping && i == 120 ? t - 1e-4f : t, pose);
                std::vector<Mat4> model;
                anim::computeModelMatrices(s, pose, model);
                const Vec3 head = (inHand * model[hand]).transformPoint({ 0, 1.3f, 0 });
                if (!std::isfinite(head.x + head.y + head.z)) return std::format("{}: the pose at {:.2f} s is not a number", path, t);
                if (i > 0) { const f32 way = (head - last).length(); fastest = (std::max)(fastest, way / dt); if (attack && windowOpen(clip, "hit", t - dt, t)) swept += way; }
                last = head;
            }
            ACH_LOG_INFO("SelfTest", "{}: head {:.1f} m/s at most, {:.2f} m while it hits", clip.name, fastest, swept);
            if (attack && swept < 1.6f) return std::format("{}: its head moves only {:.2f} m while it hits", path, swept);
            if (path != kFallClip && fastest > 40.0f) return std::format("{}: its head moves with {:.0f} m/s", path, fastest);
        }
        return {};
    }
}
