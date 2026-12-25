#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Content/Rig.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/FighterClips.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::anim
{
    using content::AnimClipAsset;
    using content::SkeletonAsset;

    namespace
    {
        std::vector<Mat4> placesOf(const SkeletonAsset& s, const Pose& p) { std::vector<Mat4> m; computeModelMatrices(s, p, m); return m; }
        f32 worstApart(const SkeletonAsset& s, const Pose& a, const Pose& b)
        {
            const std::vector<Mat4> x = placesOf(s, a), y = placesOf(s, b);
            f32 worst = 0.0f;
            for (usize i = 0; i < x.size(); ++i) worst = (std::max)(worst, (x[i].getTranslation() - y[i].getTranslation()).length());
            return worst;
        }

        std::string checkEases()
        {
            ClipSource c;
            c.frames = 40; c.looping = false;
            u32 seed = 7;
            const auto random = [&] { seed = seed * 1664525u + 1013904223u; return static_cast<f32>(seed >> 8) / 16777216.0f; };
            for (u32 round = 0; round < 200; ++round)
            {
                ClipSource::Keys<f32> keys;
                for (i32 f = 0; f <= 40; f += 1 + static_cast<i32>(random() * 9.0f)) keys.push_back({ f, random() * 4.0f - 2.0f, static_cast<KeyEase>(static_cast<u32>(random() * 3.99f)) });
                c.looping = round % 2 == 1;
                for (usize k = 0; k + 1 < keys.size(); ++k)
                    for (f32 u = 0.0f; u <= 1.0f; u += 0.05f)
                    {
                        const f32 v = valueAt(keys, static_cast<f32>(keys[k].frame) + u * static_cast<f32>(keys[k + 1].frame - keys[k].frame), c);
                        if (v < (std::min)(keys[k].value, keys[k + 1].value) - 1e-4f || v > (std::max)(keys[k].value, keys[k + 1].value) + 1e-4f) return std::format("a value swings past its keys ({})", v);
                    }
                for (const auto& k : keys) if (std::abs(valueAt(keys, static_cast<f32>(k.frame), c) - k.value) > 1e-4f) return "a key is not met";
            }
            c.looping = true;
            const ClipSource::Keys<f32> wave{ { 0, 0.0f }, { 10, 1.0f }, { 20, 0.0f }, { 30, -1.0f } };
            const f32 before = valueAt(wave, 39.99f, c), at = valueAt(wave, 0.0f, c), after = valueAt(wave, 0.01f, c);
            if (std::abs((after - at) - (at - before)) > 1e-4f || std::abs(valueAt(wave, 40.0f, c) - at) > 1e-5f) return "a loop has a kink where it starts again";
            const ClipSource::Keys<f32> holds{ { 0, 1.0f, KeyEase::Hold }, { 10, 2.0f } };
            if (valueAt(holds, 9.99f, c) != 1.0f || std::abs(valueAt(holds, 10.0f, c) - 2.0f) > 1e-5f) return "a held key does not hold";
            const ClipSource::Keys<Quat> turns{ { 0, Quat::identity() }, { 10, Quat::fromEulerDegrees({ 0, 80, 0 }) }, { 20, Quat::fromEulerDegrees({ 0, 160, 0 }) } };
            c.looping = false;
            const f32 yaw = 2.0f * std::acos(std::clamp(std::abs(valueAt(turns, 5.0f, c, Quat::identity()).w), 0.0f, 1.0f)) * 57.29578f;
            if (yaw < 36.0f || yaw > 44.0f) return std::format("half-way a turn of 80 degrees is at {:.1f}", yaw);
            return {};
        }

        std::string checkClips(content::AssetDatabase& assets, const SkeletonAsset& skel)
        {
            for (const char* path : { world::kCreatureWalk, world::kCreatureIdle, world::kSwingLeftClip })
            {
                const AnimClipAsset* clip = assets.animClip(content::AssetDatabase::idFromPath(path));
                if (!clip) continue;
                OpenReport rep;
                const ClipSource source = openClip(skel, *clip, 0.002f, &rep);
                if (rep.worstMeters > 0.006f) return std::format("{} opened with keys {:.1f} mm off", path, rep.worstMeters * 1000.0f);
                AnimClipAsset again;
                bakeSource(skel, source, again);
                Pose a, b, before;
                f32 whole = 0.0f, part = 0.0f;  // the second one: between two frames, as a part of the way that is gone in one
                for (i32 f = 0; f < source.frames * 2; ++f)
                {
                    const f32 t = static_cast<f32>(f) * 0.5f / source.rate;
                    sampleClipFast(skel, *clip, t, a);
                    sampleClipFast(skel, again, t, b);
                    const f32 off = worstApart(skel, a, b);
                    if (f % 2 == 0) { whole = (std::max)(whole, off); before = a; }
                    else part = (std::max)(part, (off - 0.006f) / (std::max)(2.0f * worstApart(skel, a, before), 1e-3f));
                }
                if (whole > 0.006f || part > 0.1f) return std::format("{} is {:.1f} mm off after opening and baking, between frames {:.0f} % of the way", path, whole * 1000.0f, part * 100.0f);

                const std::vector<u8> file = serializeAnimClip(again);
                AnimClipAsset back;
                if (!deserializeAnimClip(file.data(), file.size(), back) || !back.source) return "a clip with keys does not come back from its file";
                if (allKeys(*back.source) != allKeys(source) || back.source->travel.x != source.travel.x || back.source->frames != source.frames) return "keys changed in the file";
                for (usize cut = 8; cut + 1 < file.size(); cut += file.size() / 97 + 1)
                {
                    AnimClipAsset broken;
                    const std::vector<u8> piece(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(cut));
                    if (deserializeAnimClip(piece.data(), piece.size(), broken)) return std::format("half a file was accepted ({} of {} bytes)", cut, file.size());
                }
                again.source.reset();
                if (serializeAnimClip(again).size() >= file.size()) return "a packaged clip still carries its keys";
            }
            return {};
        }

        std::string checkKeys(const SkeletonAsset& skel)
        {
            ClipSource c;
            c.frames = 30;
            const std::string arm = skel.bones[1].name, leg = skel.bones[2].name;
            Pose p;
            p.setRestPose(skel);
            const std::vector<i32> one{ 1 }, two{ 2 };
            for (const i32 f : { 0, 10, 20 }) keyPose(c, skel, p, one, f);
            keyPose(c, skel, p, two, 5);
            keyNumber(c, RowKind::Event, "Step", 4, 1.0f);
            if (allKeys(c).size() != 5) return std::format("{} keys instead of 5", allKeys(c).size());
            KeySet moved = moveKeys(c, { { RowKind::Bone, arm, 10 }, { RowKind::Event, "Step", 4 } }, 3);
            if (!moved.contains({ RowKind::Bone, arm, 13 }) || !moved.contains({ RowKind::Event, "Step", 7 }) || allKeys(c).size() != 5) return "keys did not move together";
            moved = moveKeys(c, { { RowKind::Bone, arm, 13 } }, 7);
            if (keyFrames(c, RowKind::Bone, arm) != std::vector<i32>{ 0, 20 }) return "a key that lands on another one does not take its place";
            moved = moveKeys(c, { { RowKind::Bone, arm, 20 } }, 500);
            if (!moved.contains({ RowKind::Bone, arm, 30 })) return "a key left the clip";
            (void)moveKeys(c, { { RowKind::Bone, arm, 0 } }, 12, true);
            if (keyFrames(c, RowKind::Bone, arm) != std::vector<i32>{ 0, 12, 30 }) return "a copied key is not there";
            stretch(c, 60);
            if (c.frames != 60 || keyFrames(c, RowKind::Bone, arm) != std::vector<i32>{ 0, 24, 60 }) return "a clip made slower has its keys elsewhere";
            removeKeys(c, allKeys(c));
            if (!c.bones.empty() || !c.events.empty()) return "removed keys are still there";
            return {};
        }

        std::string checkPoses(content::AssetDatabase& assets, const SkeletonAsset& skel)
        {
            const AnimClipAsset* walk = assets.animClip(content::AssetDatabase::idFromPath(world::kCreatureWalk));
            if (!walk) return "there is no walk to work on";
            const std::vector<i32> mirror = content::mirrorBones(skel);
            const Limbs limbs = limbsOf(skel);
            if (!limbs.legs[0].whole() || !limbs.legs[1].whole() || !limbs.arms[0].whole() || limbs.hips < 0) return "arms and legs are not found";
            Pose pose, flipped, back;
            sampleClipFast(skel, *walk, 0.31f, pose);
            flipped = mirrorPose(skel, mirror, pose);
            back = mirrorPose(skel, mirror, flipped);
            if (const f32 d = worstApart(skel, pose, back); d > 1e-3f) return std::format("a pose mirrored twice is {:.1f} mm off", d * 1000.0f);
            const std::vector<Mat4> a = placesOf(skel, pose), b = placesOf(skel, flipped);
            for (i32 k = 0; k < 2; ++k)
            {
                const Vec3 here = a[static_cast<usize>(limbs.legs[k].end)].getTranslation(), there = b[static_cast<usize>(limbs.legs[1 - k].end)].getTranslation();
                if ((Vec3{ -here.x, here.y, here.z } - there).length() > 5e-3f) return std::format("a mirrored foot is {:.1f} mm from where it belongs", (Vec3{ -here.x, here.y, here.z } - there).length() * 1000.0f);
            }

            ClipSource half = openClip(skel, *walk);
            half.frames = 31;
            mirrorHalf(half, skel, mirror);
            if (half.frames % 2) return "a loop of two halves has an odd length";
            for (const i32 f : keyFrames(half, RowKind::Bone, skel.bones[static_cast<usize>(limbs.legs[0].upper)].name))
            {
                if (f >= half.frames / 2) continue;
                Pose x, y;
                sampleSource(skel, half, static_cast<f32>(f), x);
                sampleSource(skel, half, static_cast<f32>(f + half.frames / 2), y);
                const std::vector<Mat4> m = placesOf(skel, mirrorPose(skel, mirror, x)), n = placesOf(skel, y);
                const usize foot = static_cast<usize>(limbs.legs[1].upper);
                if ((m[foot].getTranslation() - n[foot].getTranslation()).length() > 0.03f) return "the second half is not the first one mirrored";
            }

            // Pulling a hand and moving the hips over standing feet.
            for (i32 k = 0; k < 2; ++k)
            {
                Pose p = pose;
                const std::vector<Mat4> m = placesOf(skel, p);
                const Vec3 to = m[static_cast<usize>(limbs.arms[k].end)].getTranslation() + (m[static_cast<usize>(limbs.arms[k].upper)].getTranslation() - m[static_cast<usize>(limbs.arms[k].end)].getTranslation()) * 0.3f + limbs.facing * 0.08f;
                if (!pullBone(skel, limbs, p, limbs.arms[k].end, to, true)) return "a hand cannot be pulled";
                if (const f32 d = (placesOf(skel, p)[static_cast<usize>(limbs.arms[k].end)].getTranslation() - to).length(); d > 2e-3f) return std::format("a hand is {:.1f} mm from where it was pulled", d * 1000.0f);
            }
            Pose p = pose;
            const std::vector<Mat4> m = placesOf(skel, p);
            if (!pullBone(skel, limbs, p, limbs.hips, m[static_cast<usize>(limbs.hips)].getTranslation() + Vec3{ 0.03f, -0.10f, 0.02f }, true)) return "the hips cannot be moved";
            const std::vector<Mat4> now = placesOf(skel, p);
            for (const Limbs::Limb& l : limbs.legs)
                if (const f32 d = (now[static_cast<usize>(l.end)].getTranslation() - m[static_cast<usize>(l.end)].getTranslation()).length(); d > 3e-3f) return std::format("a foot slid {:.1f} mm under moving hips", d * 1000.0f);
            if ((now[static_cast<usize>(limbs.hips)].getTranslation() - m[static_cast<usize>(limbs.hips)].getTranslation()).length() < 0.09f) return "the hips did not move";
            return {};
        }

        std::string checkProperties(content::AssetDatabase& assets, u64 skeletonId, const SkeletonAsset& skel)
        {
            if (!checkProperty("Light.intensity").empty() || !checkProperty("Lantern/Light.color.y").empty()) return "a good property is refused: " + checkProperty("Light.intensity") + checkProperty("Lantern/Light.color.y");
            if (checkProperty("Light.brightness").empty() || checkProperty("Light.color").empty() || checkProperty("Nothing.x").empty() || checkProperty("speed").empty()) return "a wrong property is accepted";
            ClipSource s;
            s.frames = 30;
            s.looping = false;
            keyNumber(s, RowKind::Curve, "Lantern/Light.intensity", 0, 2.0f);
            keyNumber(s, RowKind::Curve, "Lantern/Light.intensity", 30, 8.0f);
            easeKeys(s, allKeys(s), KeyEase::Linear);
            AnimClipAsset clip;
            bakeSource(skel, s, clip);
            const char* path = "selftest://t22_2_light";
            const u64 id = assets.addAnimClip(path, clip);

            world::Scene scene;
            const auto who = scene.createEntity("Bearer"), lamp = scene.createEntity("Lantern", who);
            auto& reg = scene.registry();
            reg.emplace<world::LightComponent>(lamp).intensity = 3.5f;
            auto& k = reg.emplace<world::SkinnedMeshComponent>(who);
            k.skeleton.id = skeletonId;
            k.clip.id = id;
            k.useAnimGraph = false;
            k.playing = true;
            const auto intensity = [&] { return reg.get<world::LightComponent>(lamp).intensity; };
            for (i32 f = 0; f < 5; ++f) updateSceneAnimations(scene, assets, 0.1f, true, nullptr, false, nullptr);
            if (intensity() != 3.5f) return "a clip changes the scene while nobody plays";
            reg.get<world::SkinnedMeshComponent>(who).animTime = 0.0f;
            for (i32 f = 0; f < 5; ++f) updateSceneAnimations(scene, assets, 0.1f, true, nullptr, true, nullptr);
            if (std::abs(intensity() - 5.0f) > 0.7f) return std::format("half-way the light is {:.2f} instead of 5", intensity());
            reg.get<world::SkinnedMeshComponent>(who).clip.id = 0;
            updateSceneAnimations(scene, assets, 0.1f, true, nullptr, true, nullptr);
            if (intensity() != 3.5f) return std::format("the light did not get its value back ({:.2f})", intensity());
            return {};
        }
    }

    std::string checkClipEdit(content::AssetDatabase& assets)
    {
        const SkeletonAsset skel = world::makeCreatureSkeleton();
        for (const char* c : { world::kCreatureWalk, world::kCreatureIdle, world::kSwingLeftClip }) (void)world::loadBuiltinCreature(assets, content::AssetDatabase::idFromPath(c));
        const u64 id = assets.addSkeleton("selftest://t22_2_skeleton", skel);
        for (const std::string& wrong : { checkEases(), checkClips(assets, skel), checkKeys(skel), checkPoses(assets, skel), checkProperties(assets, id, skel) }) if (!wrong.empty()) return wrong;
        return {};
    }
}
