#include <Acheron/Anim/ControlRig.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/FighterClips.h>
#include <Acheron/World/Scene.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::anim
{
    using content::AnimClipAsset;
    using content::SkeletonAsset;

    namespace
    {
        std::vector<Mat4> placesOf(const SkeletonAsset& s, const Pose& p) { std::vector<Mat4> m; computeModelMatrices(s, p, m); return m; }
        std::vector<Mat4> placesAt(const SkeletonAsset& s, const ClipSource& c, f32 frame) { Pose p; sampleSource(s, c, frame, p); return placesOf(s, p); }
        Vec3 at(const std::vector<Mat4>& m, i32 bone) { return m[static_cast<usize>(bone)].getTranslation(); }
        f32 apart(const std::vector<Mat4>& a, const std::vector<Mat4>& b)
        {
            f32 worst = 0.0f;
            for (usize i = 0; i < a.size(); ++i) worst = (std::max)(worst, (a[i].getTranslation() - b[i].getTranslation()).length());
            return worst;
        }
        f32 turnedApart(const Mat4& a, const Mat4& b) { const Quat d = world::rotationOf(a).conjugate() * world::rotationOf(b); return 2.0f * std::asin((std::min)(1.0f, Vec3{ d.x, d.y, d.z }.length())) * 57.29578f; }

        std::string checkHeld(const SkeletonAsset& skel, const Limbs& limbs, const ClipSource& idle)
        {
            const std::string foot = skel.bones[static_cast<usize>(limbs.legs[0].end)].name, left = skel.bones[static_cast<usize>(limbs.arms[0].end)].name, right = skel.bones[static_cast<usize>(limbs.arms[1].end)].name;
            Pose pose;
            // Held from frame 20 to 60 while the hips go down and aside.
            ClipSource c = idle;
            const std::vector<Mat4> free20 = placesAt(skel, c, 20.0f), free10 = placesAt(skel, c, 10.0f);
            sampleSource(skel, c, 20.0f, pose);
            if (!switchHandle(c, skel, limbs, foot, 20, pose, true)) return "a foot cannot be held";
            if (const f32 d = apart(free20, placesAt(skel, c, 20.0f)); d > 1e-3f) return std::format("holding a foot moves the body {:.1f} mm", d * 1000.0f);
            if (const f32 d = apart(free10, placesAt(skel, c, 10.0f)); d > 1e-4f) return "a foot is held before its time";
            for (const auto& [frame, way] : { std::pair{ 20, Vec3{} }, std::pair{ 40, Vec3{ 0.04f, -0.12f, 0.05f } }, std::pair{ 60, Vec3{ -0.03f, -0.05f, 0.0f } } })
            {
                sampleSource(skel, c, static_cast<f32>(frame), pose);
                pose.positions[static_cast<usize>(limbs.hips)] += way;  // the hips are at the top of this skeleton
                const i32 hips[1] = { limbs.hips };
                keyPose(c, skel, pose, hips, frame);
            }
            const Vec3 stands = at(placesAt(skel, c, 20.0f), limbs.legs[0].end);
            f32 slid = 0.0f, went = 0.0f;
            for (f32 f = 20.0f; f <= 60.0f; f += 0.5f)
            {
                const std::vector<Mat4> m = placesAt(skel, c, f);
                slid = (std::max)(slid, (at(m, limbs.legs[0].end) - stands).length());
                went = (std::max)(went, (at(m, limbs.legs[1].end) - at(free20, limbs.legs[1].end)).length());
            }
            if (slid > 1e-3f) return std::format("a held foot slides {:.1f} mm between its keys", slid * 1000.0f);
            if (went < 0.05f) return "the foot that is not held does not go along with the hips";
            sampleSource(skel, c, 60.0f, pose);
            const std::vector<Mat4> before = placesOf(skel, pose);
            if (!switchHandle(c, skel, limbs, foot, 60, pose, false)) return "a foot cannot be let go";
            if (const f32 d = apart(before, placesAt(skel, c, 60.0f)); d > 1e-3f) return std::format("letting a foot go moves the body {:.1f} mm", d * 1000.0f);
            if (holdAt(c, foot, 59.0f) < 1.0f || holdAt(c, foot, 60.0f) > 0.0f) return "a foot is let go at another time";

            // What the game plays is what the editor shows; the handles come back from the file.
            AnimClipAsset clip, back;
            bakeSource(skel, c, clip);
            for (i32 f = 0; f < c.frames; f += 7)
            {
                sampleClipFast(skel, clip, static_cast<f32>(f) / c.rate, pose);
                if (const f32 d = apart(placesOf(skel, pose), placesAt(skel, c, static_cast<f32>(f))); d > 1e-3f) return std::format("the baked clip is {:.1f} mm off its handles", d * 1000.0f);
            }
            const std::vector<u8> file = serializeAnimClip(clip);
            if (!deserializeAnimClip(file.data(), file.size(), back) || !back.source || back.source->handles.size() != 1 || allKeys(*back.source) != allKeys(c)) return "handles do not come back from the file";

            // The left hand follows the right one, 25 cm from it.
            c = idle;
            Pose reach;
            sampleSource(skel, c, 0.0f, reach);
            const Vec3 grip = at(placesOf(skel, reach), limbs.arms[1].end) + Vec3{ (limbs.legs[0].end >= 0 && at(free20, limbs.arms[0].end).x < 0.0f) ? -0.25f : 0.25f, 0.0f, 0.15f };
            if (!pullBone(skel, limbs, reach, limbs.arms[0].end, grip, true) || !switchHandle(c, skel, limbs, left, 0, reach, true)) return "a hand cannot be held";
            const std::vector<Mat4> held = placesAt(skel, c, 0.0f);
            if (!followWith(c, skel, left, right)) return "a hand cannot follow the other one";
            if (const f32 d = apart(held, placesAt(skel, c, 0.0f)); d > 1e-3f) return std::format("following moves the hand {:.1f} mm", d * 1000.0f);
            for (const auto& [frame, way] : { std::pair{ 0, Vec3{} }, std::pair{ 30, Vec3{ 0.0f, 0.18f, 0.12f } } })
            {
                sampleSource(skel, c, static_cast<f32>(frame), pose);
                if (!pullBone(skel, limbs, pose, limbs.arms[1].end, at(placesOf(skel, pose), limbs.arms[1].end) + way, true)) return "the right hand cannot be pulled";
                const i32 arm[3] = { limbs.arms[1].upper, limbs.arms[1].middle, limbs.arms[1].end };
                keyPose(c, skel, pose, arm, frame);
            }
            const auto inHand = [&](const std::vector<Mat4>& m) { const Mat4& r = m[static_cast<usize>(limbs.arms[1].end)]; return world::rotationOf(r).conjugate().rotate(at(m, limbs.arms[0].end) - r.getTranslation()); };
            const Vec3 distance = inHand(placesAt(skel, c, 0.0f));
            f32 off = 0.0f;
            for (f32 f = 0.0f; f <= 30.0f; f += 0.5f) off = (std::max)(off, (inHand(placesAt(skel, c, f)) - distance).length());
            if (off > 2e-3f) return std::format("a hand that follows the other one is {:.1f} mm away from its place", off * 1000.0f);
            if ((at(placesAt(skel, c, 30.0f), limbs.arms[0].end) - at(held, limbs.arms[0].end)).length() < 0.1f) return "the hand that follows did not move";
            if (followWith(c, skel, left, skel.bones[static_cast<usize>(limbs.arms[0].middle)].name)) return "a hand follows its own elbow";
            sampleSource(skel, c, 0.0f, pose);
            (void)switchHandle(c, skel, limbs, right, 0, pose, true);
            {
                ClipSource d = c;  // both held, the leading hand goes away by its handle
                const Vec3 was = inHand(placesAt(skel, d, 0.0f));
                Pose p = pose;
                if (!pullBone(skel, limbs, p, limbs.arms[1].end, at(placesOf(skel, p), limbs.arms[1].end) + Vec3{ 0.0f, 0.08f, 0.05f }, true)) return "the right hand cannot be pulled";
                keyHandle(d, skel, right, 0, p);
                if (const f32 far_ = (inHand(placesAt(skel, d, 0.0f)) - was).length(); far_ > 2e-3f) return std::format("a hand that follows a held one is {:.1f} mm away from its place", far_ * 1000.0f);
            }
            if (followWith(c, skel, right, left)) return "two hands follow each other";
            const std::vector<Mat4> both = placesAt(skel, c, 0.0f);
            if (!followWith(c, skel, left, "") || apart(both, placesAt(skel, c, 0.0f)) > 1e-3f) return "a hand that no longer follows is somewhere else";

            // An elbow swings, the hand stays.
            const std::vector<Mat4> now = placesAt(skel, c, 0.0f);
            const Vec3 a = at(now, limbs.arms[0].upper), h = at(now, limbs.arms[0].end), to = (a + h) * 0.5f + Vec3{ 0.05f, 0.5f, 0.1f };
            keyBend(c, left, 0, bendTowards(skel, c, left, 0.0f, to));
            const std::vector<Mat4> swung = placesAt(skel, c, 0.0f);
            if ((at(swung, limbs.arms[0].end) - h).length() > 1e-3f) return "a hand moves with its elbow";
            const Vec3 line = (h - a).normalized(), is = at(swung, limbs.arms[0].middle) - a, want = to - a;
            const Vec3 across = is - line * Vec3::dot(is, line), wanted = want - line * Vec3::dot(want, line);
            if (Vec3::dot(across.normalized(), wanted.normalized()) < 0.999f) return "an elbow does not point where it was pulled";
            return {};
        }

        std::string checkGround(const SkeletonAsset& skel, const Limbs& limbs, const ClipSource& idle)
        {
            const std::string foot = skel.bones[static_cast<usize>(limbs.legs[0].end)].name;
            ClipSource c;
            c.frames = 32;
            c.rate = 30.0f;
            c.rootMotion = true;
            c.travel = limbs.facing * 0.35f;
            Pose pose;
            sampleSource(skel, idle, 0.0f, pose);
            const Vec3 here = at(placesOf(skel, pose), limbs.legs[0].end);  // the body goes down, the foot does not
            pose.positions[static_cast<usize>(limbs.hips)].y -= 0.12f;
            std::vector<i32> all;
            for (i32 i = 0; i < static_cast<i32>(skel.bones.size()); ++i) all.push_back(i);
            keyPose(c, skel, pose, all, 0);
            // It stands from frame 24 over the seam to frame 8, and goes ahead in between.
            const auto put = [&](i32 frame, const Vec3& p) { Pose q = pose; (void)pullBone(skel, limbs, q, limbs.legs[0].end, p, true); if (!handleOf(c, foot)) (void)switchHandle(c, skel, limbs, foot, 0, q, true); keyHandle(c, skel, foot, frame, q); };
            put(0, here);
            if (!followWith(c, skel, foot, kFollowsGround)) return "a foot cannot stand on the ground";
            const Vec3 step = c.travel * (1.0f / 32.0f);
            put(8, here - step * 8.0f);
            put(16, here + Vec3{ 0.0f, 0.06f, 0.0f });
            put(24, here + step * 8.0f);
            f32 slid = 0.0f;
            for (f32 f = -8.0f; f <= 8.0f; f += 0.5f) slid = (std::max)(slid, (at(placesAt(skel, c, f < 0.0f ? f + 32.0f : f), limbs.legs[0].end) + step * f - here).length());
            if (slid > 1e-3f) return std::format("a foot on the ground slides {:.1f} mm, seam included", slid * 1000.0f);
            // In the air over the seam: no key at the first frame, and still no jump there.
            put(24, here + Vec3{ 0.0f, 0.05f, 0.0f } - step * 4.0f);
            removeKeys(c, { { RowKind::Handle, foot, 0 } });
            const f32 jump = (at(placesAt(skel, c, 31.99f), limbs.legs[0].end) - at(placesAt(skel, c, 0.01f), limbs.legs[0].end)).length();
            return holdAt(c, foot, 0.0f) < 1.0f || jump > 5e-3f ? std::format("a foot jumps {:.1f} mm where the animation starts again", jump * 1000.0f) : std::string();
        }

        std::string checkMirrored(const SkeletonAsset& skel, const Limbs& limbs, const ClipSource& idle)
        {
            const std::vector<i32> mirror = content::mirrorBones(skel);
            const std::string foot = skel.bones[static_cast<usize>(limbs.legs[0].end)].name, other = skel.bones[static_cast<usize>(limbs.legs[1].end)].name;
            ClipSource c = idle;
            c.frames = 40;
            KeySet late;
            for (const KeyRef& k : allKeys(c)) if (k.frame >= 20) late.insert(k);
            removeKeys(c, late);
            Pose pose;
            sampleSource(skel, c, 0.0f, pose);
            (void)pullBone(skel, limbs, pose, limbs.legs[0].end, at(placesOf(skel, pose), limbs.legs[0].end) + limbs.facing * 0.12f + Vec3{ 0, 0.05f, 0 }, true);
            (void)switchHandle(c, skel, limbs, foot, 0, pose, true);
            keyBend(c, foot, 0, 40.0f);
            mirrorHalf(c, skel, mirror);
            if (holdAt(c, foot, 10.0f) < 1.0f || holdAt(c, foot, 30.0f) > 0.0f || holdAt(c, other, 10.0f) > 0.0f || holdAt(c, other, 30.0f) < 1.0f) return "the mirrored half holds the wrong foot";
            for (const f32 f : { 0.0f, 9.0f, 15.0f })
            {
                Vec3 a = at(placesAt(skel, c, f), limbs.legs[0].end);
                const Vec3 b = at(placesAt(skel, c, f + 20.0f), limbs.legs[1].end);
                a.x = -a.x;
                Vec3 knee = at(placesAt(skel, c, f), limbs.legs[0].middle);
                knee.x = -knee.x;
                if (const f32 off = (knee - at(placesAt(skel, c, f + 20.0f), limbs.legs[1].middle)).length(); off > 1e-2f) return std::format("a mirrored knee is {:.1f} mm from where it belongs", off * 1000.0f);
                if ((a - b).length() > 5e-3f) return std::format("a mirrored held foot is {:.1f} mm from where it belongs", (a - b).length() * 1000.0f);
            }
            return {};
        }

        std::string checkRigHandles(const SkeletonAsset& skel, const Limbs& limbs, const ClipSource& idle)
        {
            content::RigAsset rig;
            i32 tail = -1;  // the longest chain that is no limb: its last bone
            for (usize i = 0; i < skel.bones.size(); ++i) if (skel.bones[i].name.starts_with("Tail")) tail = static_cast<i32>(i);
            if (tail >= 0) rig.chains.push_back({ skel.bones[static_cast<usize>(tail)].name, 5 });
            const std::vector<RigHandle> handles = controlRig(skel, limbs, &rig);
            const auto of = [&](i32 bone) -> const RigHandle* { for (const auto& h : handles) if (h.bone == bone) return &h; return nullptr; };
            i32 limbHandles = 0, chains = 0;
            for (const auto& h : handles) { limbHandles += h.kind == HandleKind::Limb; chains += h.kind == HandleKind::Chain; }
            if (!of(limbs.hips) || limbHandles != 4 || !of(limbs.head) || chains != (tail >= 0 ? 3 : 2)) return std::format("the rig has {} limbs and {} chains", limbHandles, chains);

            Pose pose;
            sampleSource(skel, idle, 0.0f, pose);
            const std::vector<Mat4> m = placesOf(skel, pose);
            for (const auto& h : handles)
            {
                if (h.kind != HandleKind::Chain) continue;
                Pose p = pose;
                const Vec3 base = at(m, h.chain.front()), now = at(m, h.bone), to = base + Quat::fromAxisAngle({ 1, 0, 0 }, 0.35f).rotate(now - base) * 0.98f;
                if (!moveHandle(skel, limbs, h, p, to, true)) return "a chain cannot be pulled";
                if (const f32 d = (at(placesOf(skel, p), h.bone) - to).length(); d > 3e-3f) return std::format("'{}' is {:.1f} mm from where it was pulled", skel.bones[static_cast<usize>(h.bone)].name, d * 1000.0f);
                p = pose;
                const Quat want = Quat::fromAxisAngle(Vec3{ 0.3f, 1.0f, 0.2f }.normalized(), 0.6f) * world::rotationOf(m[static_cast<usize>(h.bone)]);
                (void)turnHandle(skel, limbs, h, p, want, true);
                const std::vector<Mat4> t = placesOf(skel, p);
                if (const f32 d = turnedApart(Mat4::trs({}, want, { 1, 1, 1 }), t[static_cast<usize>(h.bone)]); d > 0.5f) return std::format("a chain turned {:.1f} degrees too far or too little", d);
                if (turnedApart(m[static_cast<usize>(h.chain.front())], t[static_cast<usize>(h.chain.front())]) < 3.0f) return "a chain turns only at its end";
            }
            // An elbow by its handle: the hand stays.
            for (const auto& h : handles)
            {
                if (h.kind != HandleKind::Bend) continue;
                Pose p = pose;
                (void)pullBone(skel, limbs, p, limbs.hips, at(m, limbs.hips) - Vec3{ 0, 0.08f, 0 }, true);
                const std::vector<Mat4> was = placesOf(skel, p);
                const i32 end = limbOf(limbs, h.limb).end;
                (void)moveHandle(skel, limbs, h, p, at(was, h.bone) + Vec3{ h.limb % 2 ? -0.2f : 0.2f, 0.05f, 0.0f }, true);
                if (const f32 d = (at(placesOf(skel, p), end) - at(was, end)).length(); d > 2e-3f) return std::format("a hand or foot moves {:.1f} mm with its elbow or knee", d * 1000.0f);
            }
            // Posing with six handles, both feet and a hand held: hips, chest, head, two hands and a knee; the clip shows the same pose.
            {
                ClipSource c = idle;
                const i32 arm = limbs.arms[0].end;
                Pose p = pose;
                for (const i32 b : { limbs.legs[0].end, limbs.legs[1].end, arm }) (void)switchHandle(c, skel, limbs, skel.bones[static_cast<usize>(b)].name, 0, p, true);
                const std::vector<Mat4> start = placesAt(skel, c, 0.0f);
                i32 moved = 0;
                for (const auto& [bone, way] : { std::pair{ limbs.hips, Vec3{ 0.05f, -0.1f, 0.03f } }, std::pair{ handles.back().bone, Vec3{ 0.04f, -0.01f, 0.05f } }, std::pair{ limbs.head, Vec3{ 0.0f, -0.02f, 0.03f } },
                                                 std::pair{ arm, Vec3{ 0.0f, 0.1f, 0.1f } }, std::pair{ limbs.arms[1].end, Vec3{ 0.0f, 0.15f, 0.12f } }, std::pair{ limbs.legs[0].middle, Vec3{ 0.15f, 0.0f, 0.1f } } })
                {
                    const RigHandle* h = of(bone);
                    if (!h) return "a handle is missing";
                    sampleSource(skel, c, 0.0f, p);
                    const Pose before = p;
                    if (!moveHandle(skel, limbs, *h, p, at(placesOf(skel, p), bone) + way, false)) return "a handle cannot be pulled";
                    keepHeld(skel, c, 0.0f, p, bone);
                    std::vector<i32> changed;
                    for (usize b = 0; b < skel.bones.size(); ++b)
                    {
                        const Quat d = before.rotations[b].conjugate() * p.rotations[b];
                        if (Vec3{ d.x, d.y, d.z }.lengthSq() > 1e-10f || (before.positions[b] - p.positions[b]).lengthSq() > 1e-12f) changed.push_back(static_cast<i32>(b));
                    }
                    keyHeldPose(c, skel, p, changed, 0, bone);
                    ++moved;
                    if (const f32 d = apart(placesOf(skel, p), placesAt(skel, c, 0.0f)); d > 2e-3f) return std::format("after pulling '{}' the clip shows a pose {:.1f} mm off", skel.bones[static_cast<usize>(bone)].name, d * 1000.0f);
                }
                const std::vector<Mat4> now = placesAt(skel, c, 0.0f);
                for (const auto& l : limbs.legs) if (const f32 d = (at(now, l.end) - at(start, l.end)).length(); d > 2e-3f) return std::format("a held foot went {:.1f} mm while posing", d * 1000.0f);
                // Left and right change places at another frame, held limbs included.
                const std::vector<i32> mirror = content::mirrorBones(skel), all = [&] { std::vector<i32> v; for (i32 b = 0; b < static_cast<i32>(skel.bones.size()); ++b) v.push_back(b); return v; }();
                sampleSource(skel, c, 0.0f, p);
                const Pose flipped = mirrorPose(skel, mirror, p);
                keyHeldPose(c, skel, flipped, all, 20, -1);
                if (const f32 d = apart(placesOf(skel, flipped), placesAt(skel, c, 20.0f)); d > 2e-3f) return std::format("a mirrored pose with held limbs is {:.1f} mm off", d * 1000.0f);
                if ((at(placesAt(skel, c, 20.0f), limbs.legs[1].middle) - at(now, limbs.legs[1].middle)).length() < 0.05f) return "knees do not change places in a mirrored pose";
                ClipSource saved;  // the same by way of a saved pose, on legs that were stretched before
                saved.frames = 1;
                saved.looping = false;
                keyPose(saved, skel, p, all, 0);
                Pose rest;
                rest.setRestPose(skel);
                keyHeldPose(c, skel, rest, all, 40, -1);
                sampleSource(skel, c, 40.0f, rest);
                const Pose used = blendSavedPose(skel, rest, saved, mirror, 1.0f, -1);
                if (const f32 d = apart(placesOf(skel, flipped), placesOf(skel, used)); d > 2e-3f) return std::format("a saved pose is mirrored {:.1f} mm off", d * 1000.0f);
                keyHeldPose(c, skel, used, all, 40, -1);
                if (const f32 d = apart(placesOf(skel, used), placesAt(skel, c, 40.0f)); d > 2e-3f) return std::format("a saved pose with held limbs is {:.1f} mm off", d * 1000.0f);
                if (moved != 6 || (at(now, arm) - at(start, arm)).length() < 0.1f) return "a held hand cannot be pulled";
            }
            // A saved pose: half of it, mirrored, below one bone only.
            {
                const std::vector<i32> mirror = content::mirrorBones(skel);
                Pose raised = pose;
                (void)pullBone(skel, limbs, raised, limbs.arms[1].end, at(m, limbs.arms[1].end) + Vec3{ 0.0f, 0.3f, 0.2f }, true);
                ClipSource saved;
                saved.frames = 1;
                saved.looping = false;
                std::vector<i32> all;
                for (i32 b = 0; b < static_cast<i32>(skel.bones.size()); ++b) all.push_back(b);
                keyPose(saved, skel, raised, all, 0);
                if (apart(placesOf(skel, blendSavedPose(skel, pose, saved, {}, 1.0f, -1)), placesOf(skel, raised)) > 1e-3f) return "a saved pose does not come back";
                if (apart(placesOf(skel, blendSavedPose(skel, pose, saved, {}, 0.0f, -1)), m) > 1e-3f) return "a pose with no strength moves something";
                const std::vector<Mat4> arm = placesOf(skel, blendSavedPose(skel, pose, saved, mirror, 1.0f, limbs.arms[0].upper));
                if ((at(arm, limbs.arms[0].end) - at(m, limbs.arms[0].end)).length() < 0.2f || (at(arm, limbs.arms[1].end) - at(m, limbs.arms[1].end)).length() > 1e-3f) return "a mirrored pose goes to the wrong arm";
            }
            // The rig file keeps the chains.
            // The rig file keeps the chains.
            rig.name = "check"; rig.skeleton = "selftest://none";
            const auto back = content::readRig(content::writeRig(rig));
            if (!back || back->chains.size() != rig.chains.size() || (tail >= 0 && back->chains[0].length != 5)) return "handles do not come back from the rig file";
            return {};
        }

        std::string checkGoals(content::AssetDatabase& assets, u64 skeletonId, u64 clip, const SkeletonAsset& skel, const Limbs& limbs)
        {
            using namespace world;
            Scene scene;
            const auto who = scene.createEntity("Reacher"), body = scene.createEntity("Body", who), lever = scene.createEntity("Lever"), staff = scene.createEntity("Staff", who), grip = scene.createEntity("Grip", staff);
            auto& reg = scene.registry();
            auto& s = reg.emplace<SkinnedMeshComponent>(body);
            s.skeleton.id = skeletonId;
            s.clip.id = clip;
            s.useAnimGraph = false;
            scene.transform(who).position = { 5000.0, 2.0, -300.0 };
            scene.transform(who).rotation = Quat::fromEulerDegrees({ 0, 70, 0 });
            const std::string left = skel.bones[static_cast<usize>(limbs.arms[0].end)].name, right = skel.bones[static_cast<usize>(limbs.arms[1].end)].name;
            scene.updateTransforms();
            updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
            const Mat4 W = scene.transform(body).world;
            const Vec3 shoulder = at(s.boneModelMatrices, limbs.arms[0].upper);
            const Vec3 wantModel = shoulder + limbs.facing * 0.35f + Vec3{ 0, -0.15f, 0 };
            scene.transform(lever).position = DVec3(W.transformPoint(wantModel));
            {
                auto& g = reg.emplace<HandleGoalComponent>(lever);
                g.handle = left;
                g.character.uuid = scene.uuid(who);
                g.blend = 0.5f;
            }
            scene.updateTransforms();
            const auto step = [&](i32 frames) { for (i32 i = 0; i < frames; ++i) { updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr); scene.updateTransforms(); } };
            const Vec3 start = at(s.boneModelMatrices, limbs.arms[0].end);
            step(6);
            const f32 on = (at(s.boneModelMatrices, limbs.arms[0].end) - start).length(), whole = (wantModel - start).length();
            if (on < 0.02f || on > whole * 0.8f) return std::format("a hand jumps to its goal ({:.2f} of {:.2f} m after 0.1 s)", on, whole);
            step(40);
            if (const f32 d = (at(s.boneModelMatrices, limbs.arms[0].end) - wantModel).length(); d > 5e-3f) return std::format("a hand is {:.1f} mm from its goal", d * 1000.0f);
            reg.get<HandleGoalComponent>(lever).enabled = false;
            step(60);
            if (!s.goals.empty()) return "a goal that is off still pulls";

            // The second grip of a staff in the right hand, in the same frame as the hand moves.
            auto& a = reg.emplace<AttachToBoneComponent>(staff);
            a.bone = right;
            const Vec3 toOther = at(s.boneModelMatrices, limbs.arms[0].upper) - at(s.boneModelMatrices, limbs.arms[1].upper);
            const Mat4& hand = s.boneModelMatrices[static_cast<usize>(limbs.arms[1].end)];
            scene.transform(grip).position = DVec3(rotationOf(hand).conjugate().rotate(toOther.normalized() * 0.25f + limbs.facing * 0.1f + Vec3{ 0, 0.12f, 0 }));
            auto& g = reg.emplace<HandleGoalComponent>(grip);
            g.handle = left;
            g.blend = 0.0f;
            const Vec3 local = scene.transform(grip).position.toFloat();
            f32 worst = 0.0f;
            for (i32 i = 0; i < 40; ++i)
            {
                if (i == 20)  // the hand that carries the staff gets a goal of its own
                {
                    auto& r = reg.get<HandleGoalComponent>(lever);
                    r.handle = right;
                    r.enabled = true;
                    r.turn = false;
                    scene.transform(lever).position = DVec3(W.transformPoint(at(s.boneModelMatrices, limbs.arms[1].end) + Vec3{ 0.0f, 0.12f, 0.06f }));
                    scene.updateTransforms();
                }
                step(1);
                const auto& m = s.boneModelMatrices;
                worst = (std::max)(worst, (at(m, limbs.arms[0].end) - m[static_cast<usize>(limbs.arms[1].end)].transformPoint(local)).length());
            }
            {
                Pose p;
                p.setRestPose(skel);
                const auto t0 = std::chrono::steady_clock::now();
                for (i32 i = 0; i < 2000; ++i) applyGoals(skel, s.goals, p);
                ACH_LOG_INFO("SelfTest", "T22.3: a hand goal costs {:.2f} us on {} bones", std::chrono::duration<f64, std::micro>(std::chrono::steady_clock::now() - t0).count() / (2000.0 * static_cast<f64>(s.goals.size())), skel.bones.size());
            }
            return worst > 5e-3f ? std::format("the second hand is {:.1f} mm from the grip", worst * 1000.0f) : std::string();
        }
    }

    std::string checkControlRig(content::AssetDatabase& assets)
    {
        const u64 clipId = content::AssetDatabase::idFromPath(world::kCreatureIdle), skeletonId = content::AssetDatabase::idFromPath("builtin://skeleton/creature");
        const AnimClipAsset* clip = assets.animClip(clipId);
        const SkeletonAsset* skel = assets.skeleton(skeletonId);
        if (!clip || !skel) return "there is no creature";
        const Limbs limbs = limbsOf(*skel);
        const ClipSource idle = openClip(*skel, *clip);
        if (std::string e = checkHeld(*skel, limbs, idle); !e.empty()) return e;
        if (std::string e = checkGround(*skel, limbs, idle); !e.empty()) return e;
        if (std::string e = checkMirrored(*skel, limbs, idle); !e.empty()) return e;
        if (std::string e = checkRigHandles(*skel, limbs, idle); !e.empty()) return e;
        return checkGoals(assets, skeletonId, clipId, *skel, limbs);
    }
}
