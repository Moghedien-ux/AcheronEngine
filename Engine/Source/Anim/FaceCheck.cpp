// Self-test of T26.7: voices, bones and shapes of faces, eyes, and a conversation whose lines move a face that nobody has animated.
#include <Acheron/Anim/Face.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Story/Story.h>
#include <Acheron/World/Morph.h>
#include <Acheron/World/Scene.h>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::anim
{
    using namespace content;
    using world::FaceComponent;
    using world::MeshRendererComponent;
    using world::Scene;
    using world::SkinnedMeshComponent;
    using enum FaceMove;

    namespace
    {
        constexpr f32 kDeg = 3.14159265f / 180.0f;
        struct Named { const char* name; const char* parent; Vec3 at; };

        // A head like those of people that were made with bones in their faces. `mirrored`: its left is at -x. Every bone is turned some odd way.
        SkeletonAsset headOf(bool mirrored, bool back = false)
        {
            const Named bones[] = {
                { "Hips", "", { 0, 1.0f, 0 } }, { "Neck", "Hips", { 0, 1.52f, -0.01f } }, { "Head", "Neck", { 0, 1.587f, 0.008f } }, { "Head_end", "Head", { 0, 1.8f, 0 } },
                { "LEye", "Head", { 0.032f, 1.686f, 0.094f } }, { "REye", "Head", { -0.032f, 1.686f, 0.094f } },
                { "LEyeBlinkTop", "Head", { 0.033f, 1.6916f, 0.1095f } }, { "REyeBlinkTop", "Head", { -0.033f, 1.6916f, 0.1095f } },
                { "LEyeBlinkBottom", "Head", { 0.034f, 1.6764f, 0.1103f } }, { "REyeBlinkBottom", "Head", { -0.034f, 1.6764f, 0.1103f } },
                { "LInnerEyebrow", "Head", { 0.026f, 1.7013f, 0.121f } }, { "RInnerEyebrow", "Head", { -0.026f, 1.7013f, 0.121f } },
                { "LOuterEyebrow", "Head", { 0.049f, 1.6985f, 0.109f } }, { "ROuterEyebrow", "Head", { -0.049f, 1.6985f, 0.109f } },
                { "LMouthCorner", "Head", { 0.0277f, 1.6112f, 0.120f } }, { "RMouthCorner", "Head", { -0.0277f, 1.6112f, 0.120f } },
                { "MUpperLip", "Head", { 0, 1.6194f, 0.133f } }, { "MJaw", "Head", { 0, 1.6177f, 0.025f } }, { "MBottomLip", "MJaw", { 0, 1.6066f, 0.133f } },
            };
            SkeletonAsset s;
            s.name = "Face";
            std::vector<Mat4> rest;
            u32 k = 0;
            for (const Named& b : bones)
            {
                BoneInfo i;
                i.name = b.name;
                i.parentIndex = s.findBone(b.parent);
                const Vec3 at{ mirrored != back ? -b.at.x : b.at.x, b.at.y, back ? -b.at.z : b.at.z };
                const Quat turn = (Quat::fromAxisAngle({ 0, 1, 0 }, 0.7f * static_cast<f32>(k)) * Quat::fromAxisAngle({ 1, 0, 0 }, 1.1f * static_cast<f32>(k))).normalized();
                ++k;
                const Mat4 m = Mat4::rotation(turn).withTranslation(at);
                const Mat4 local = i.parentIndex >= 0 ? m * rest[static_cast<usize>(i.parentIndex)].inverse() : m;
                const Quat above = i.parentIndex >= 0 ? (Quat::fromAxisAngle({ 0, 1, 0 }, 0.7f * static_cast<f32>(i.parentIndex)) * Quat::fromAxisAngle({ 1, 0, 0 }, 1.1f * static_cast<f32>(i.parentIndex))).normalized() : Quat::identity();
                i.restPosition = local.getTranslation();
                i.restRotation = (above.conjugate() * turn).normalized();
                i.inverseBindMatrix = m.inverse();
                rest.push_back(m);
                s.bones.push_back(std::move(i));
            }
            return s;
        }

        std::string checkBones()
        {
            for (u32 kind = 0; kind < 4; ++kind)
            {
                const bool mirrored = (kind & 1) != 0, back = (kind & 2) != 0;
                const f32 z = back ? -1.0f : 1.0f;
                const SkeletonAsset skel = headOf(mirrored, back);
                const FaceRig rig = findFace(skel);
                if (rig.head != skel.findBone("Head") || rig.neck != skel.findBone("Neck") || rig.eyes.size() != 2 || std::abs(rig.unit - 0.064f) > 0.002f) return "head, neck and eyes are not found";
                const auto pose = [&](std::initializer_list<std::pair<FaceMove, f32>> moves, FaceState s = {}) {
                    for (const auto& [m, w] : moves) s.moves[static_cast<usize>(m)] = w;
                    Pose p;
                    p.setRestPose(skel);
                    applyFace(skel, rig, s, 1.0f, true, p);
                    std::vector<Mat4> model;
                    computeModelMatrices(skel, p, model);
                    return model; };
                const std::vector<Mat4> rest = pose({});
                const auto moved = [&](const std::vector<Mat4>& m, const char* bone) { const usize b = static_cast<usize>(skel.findBone(bone)); return m[b].getTranslation() - rest[b].getTranslation(); };
                for (usize i = 0; i < skel.bones.size(); ++i)
                    if ((rest[i].getTranslation() - skel.bones[i].inverseBindMatrix.inverse().getTranslation()).length() > 1e-4f) return "a face at rest is not the rest pose";
                const auto shut = pose({ { BlinkL, 1.0f } });
                const f32 open = (rest[static_cast<usize>(skel.findBone("LEyeBlinkTop"))].getTranslation() - rest[static_cast<usize>(skel.findBone("LEyeBlinkBottom"))].getTranslation()).length();
                const f32 left = (shut[static_cast<usize>(skel.findBone("LEyeBlinkTop"))].getTranslation() - shut[static_cast<usize>(skel.findBone("LEyeBlinkBottom"))].getTranslation()).length();
                if (left > open * 0.2f || moved(shut, "REyeBlinkTop").length() > 1e-5f) return std::format("a blink of the left eye leaves {:.1f} of {:.1f} mm open", left * 1000.0f, open * 1000.0f);
                const auto jaw = pose({ { JawOpen, 1.0f } });
                if (moved(jaw, "MBottomLip").y > -0.015f || moved(jaw, "MBottomLip").y < -0.06f || moved(jaw, "MUpperLip").length() > 0.004f || moved(jaw, "LMouthCorner").y > -0.004f) return "the jaw does not open the mouth";
                const auto smile = pose({ { SmileL, 1.0f } });
                const f32 out = mirrored != back ? -1.0f : 1.0f;
                if (moved(smile, "LMouthCorner").y < 0.005f || moved(smile, "LMouthCorner").x * out < 0.003f || moved(smile, "RMouthCorner").length() > 1e-5f) return "a smile on the left is not one";
                const auto round = pose({ { MouthRound, 1.0f } }), wide = pose({ { MouthWide, 1.0f } });
                if (moved(round, "LMouthCorner").x * out > -0.005f || moved(round, "MUpperLip").z * z < 0.004f || moved(wide, "LMouthCorner").x * out < 0.005f) return "\"oo\" and \"ee\" do not move the lips";
                const auto brows = pose({ { BrowInnerUp, 1.0f } });
                if (moved(brows, "LInnerEyebrow").y < 0.005f || moved(brows, "ROuterEyebrow").y > 0.004f) return "the brows do not rise";
                // where it looks: 40 degrees to one side and 10 up, half of it by the head
                FaceState s;
                s.share = 1.0f; s.headYaw = 20.0f * kDeg; s.headPitch = 5.0f * kDeg; s.eyeYaw = 40.0f * kDeg; s.eyePitch = 10.0f * kDeg;
                const auto look = pose({}, s);
                for (const char* bone : { "Head", "LEye", "REye" })
                {
                    const usize b = static_cast<usize>(skel.findBone(bone));
                    const Vec3 local = rest[b].inverse().transformVector({ 0, 0, z }), d = look[b].transformVector(local);
                    const f32 yaw = std::atan2(d.x * z, d.z * z) / kDeg, pitch = std::asin(d.y) / kDeg, wantYaw = b == static_cast<usize>(rig.head) ? 20.0f : 40.0f, wantPitch = b == static_cast<usize>(rig.head) ? 5.0f : 10.0f;
                    if (std::abs(yaw - wantYaw) > 1.0f || std::abs(pitch - wantPitch) > 1.0f) return std::format("{} looks {:.1f} and {:.1f} degrees, {:.1f} and {:.1f} are wanted", bone, yaw, pitch, wantYaw, wantPitch);
                }
                if (moved(look, "LEyeBlinkTop").y < 0.0f) return "the lids do not go with the eyes";
            }
            SkeletonAsset odd = headOf(false);
            odd.bones[static_cast<usize>(odd.findBone("MJaw"))].name = "Kiefer";
            const FaceRig other = findFace(odd, "jawOpen = Kiefer");
            if (std::ranges::none_of(other.parts, [&](const FaceRig::Part& p) { return p.bone == odd.findBone("Kiefer") && p.move == JawOpen; })) return "a bone that is named by hand is not used";
            return {};
        }

        MeshAsset shapesOf(std::initializer_list<const char*> names)
        {
            MeshAsset m;
            for (const char* n : names) { MorphTarget t; t.name = n; t.deltas.push_back({ 0, { 0, 0.1f, 0 }, {} }); m.morphs.push_back(std::move(t)); }
            return m;
        }
        std::string checkShapes()
        {
            const auto has = [](const std::vector<FaceShape>& s, const char* name, FaceMove m) { return std::ranges::any_of(s, [&](const FaceShape& k) { return k.name == name && k.move == m; }); };
            const auto a = findShapes(shapesOf({ "blendShape1.jawOpen", "eyeBlink_L", "eyeBlinkLeft", "mouthSmileRight", "viseme_aa", "Nose Long", "Happy" }));
            if (!has(a, "blendShape1.jawOpen", JawOpen) || !has(a, "eyeBlinkLeft", BlinkL) || !has(a, "mouthSmileRight", SmileR)) return "shapes with common names are not found";
            if (has(a, "viseme_aa", JawOpen) || a.size() > 5) return "shapes are used twice";
            const auto b = findShapes(shapesOf({ "viseme_PP", "viseme_aa", "viseme_U", "Joy", "Blink" }));
            if (!has(b, "viseme_PP", LipsPress) || !has(b, "viseme_aa", JawOpen) || !has(b, "viseme_U", MouthRound) || !has(b, "Joy", Happy) || !has(b, "Blink", BlinkR)) return "one shape for a sound is not used";
            const auto c = findShapes(shapesOf({ "Mund Auf", "Lid" }), "jawOpen = Mund Auf 0.5; blinkL = Lid; nothing = Lid");
            if (!has(c, "Mund Auf", JawOpen) || !has(c, "Lid", BlinkL) || c.size() != 2 || std::abs(c[0].weight - 0.5f) > 1e-6f) return "names given by hand are not used";
            return {};
        }

        constexpr const char* kTalker = R"(
on go() {
    say "Maybe we should ask my mother about the boat!"
    say "And this one was recorded." voice "selftest://voice"
}
)";
        // Two people, one of them talks; nobody has set a key.
        std::string checkTalk(AssetDatabase& assets, std::string& said)
        {
            const u64 skeleton = assets.addSkeleton("selftest://faceSkeleton", headOf(false, true));
            MeshAsset shapes = shapesOf({ "jawOpen", "eyeBlinkLeft", "browInnerUp", "mouthPucker" });
            MeshData data;
            data.vertices.resize(3);
            data.vertices[1].position = { 0.1f, 0, 0 }; data.vertices[2].position = { 0, 0.1f, 0 };
            data.indices = { 0, 1, 2 };
            const u64 mesh = assets.addMesh("selftest://faceMesh", "Face", std::move(data), false);
            const_cast<MeshAsset*>(assets.mesh(mesh))->morphs = shapes.morphs;
            {   // a voice: "ah" and nothing by turns
                auto pcm = std::make_shared<std::vector<i16>>();
                f32 y1[3]{}, y2[3]{}, phase = 0.0f;
                for (u32 i = 0; i < 48000 * 2; ++i)
                {
                    phase += 120.0f / 48000.0f;
                    f32 x = 0.0f;
                    if (phase >= 1.0f) { phase -= 1.0f; x = 1.0f; }
                    constexpr f32 f[3] = { 730, 1090, 2440 }, b[3] = { 70, 90, 140 };
                    for (u32 k = 0; k < 3; ++k)
                    {
                        const f32 r = std::exp(-3.14159f * b[k] / 48000.0f), c = 2.0f * r * std::cos(6.28318f * f[k] / 48000.0f), y = (1.0f - c + r * r) * x + c * y1[k] - r * r * y2[k];
                        y2[k] = y1[k]; y1[k] = y; x = y;
                    }
                    pcm->push_back(static_cast<i16>(std::clamp(x * ((i / 12000) & 1 ? 0.0f : 1.0f) * 900000.0f, -30000.0f, 30000.0f)));
                }
                AudioClipAsset clip;
                clip.sampleRate = 48000; clip.channels = 1; clip.frames = pcm->size(); clip.pcm16 = std::move(pcm);
                (void)assets.addAudioClip("selftest://voice", std::move(clip));
            }
            ScriptAsset script;
            script.source = kTalker;
            (void)assets.addScript("selftest://FaceTalker.achscript", std::move(script));
            ClassAsset c{};
            c.name = "FaceTalker";
            c.json = R"({ "format": "AcheronClass", "version": 1, "name": "FaceTalker", "settings": { "logic": "selftest://FaceTalker.achscript" }, "components": { "Face": {} } })";
            const u64 cls = assets.addClass("selftest://FaceTalker", std::move(c));

            for (const f32 dt : { 1.0f / 60.0f, 1.0f / 30.0f, 1.0f / 144.0f })
            {
                Scene scene;
                entity::EntityRuntime rt;
                story::StorySystem story;
                story.quiet = true;
                rt.story = &story;
                const ecs::EntityId talker = assets.classLibrary().spawn(scene, cls, {}), listener = scene.createEntity("Listener"), box = scene.createEntity("Mask");
                const auto body = [&](ecs::EntityId e) {
                    auto& sk = scene.registry().emplace<SkinnedMeshComponent>(e);
                    sk.skeleton.id = skeleton; sk.useAnimGraph = false;
                    scene.registry().emplace<MeshRendererComponent>(e).mesh.id = mesh; };
                body(talker);
                body(listener);
                scene.registry().emplace<FaceComponent>(listener).mood = world::Mood::Happy;
                scene.registry().emplace<MeshRendererComponent>(box).mesh.id = mesh;   // a mask without bones
                scene.registry().emplace<FaceComponent>(box).looks = false;
                scene.transform(box).position = { 4, 0, 0 };
                scene.transform(listener).position = { 1.5, 0, -1.5 };
                scene.transform(listener).rotation = Quat::fromAxisAngle({ 0, 1, 0 }, 3.14159265f);
                scene.updateTransforms();
                rt.begin(scene, assets);
                story.begin(rt, scene, assets);
                const auto frame = [&] { rt.tick(dt, {}); updateSceneAnimations(scene, assets, dt, true, nullptr, true, nullptr, &rt.facts); scene.updateTransforms(); };
                const auto weight = [&](ecs::EntityId e, const char* shape) {
                    std::vector<f32> w;
                    (void)world::morphWeights(*assets.mesh(mesh), scene.registry().tryGet<world::MorphComponent>(e), scene.registry().tryGet<SkinnedMeshComponent>(e), w);
                    for (usize i = 0; i < w.size(); ++i) if (assets.mesh(mesh)->morphs[i].name == shape) return w[i];
                    return 0.0f; };
                std::string wrong;
                const auto run = [&] {
                    frame();
                    u32 chance = 7919;  // the same glances in every run: one may look aside for as long as is measured
                    for (const ecs::EntityId e : { talker, listener, box })
                    {
                        FaceState& st = *scene.registry().get<FaceComponent>(e).state.ptr;
                        st.chance = chance *= 31u; st.clock = 0.0; st.nextBlink = 1.0f; st.nextGlance = 0.3f;
                    }
                    for (u32 i = 0; i < 30; ++i) frame();
                    if (weight(talker, "jawOpen") > 0.01f) return std::string("it speaks before it does");
                    rt.send(ecs::kNullEntity, talker, rt.declareMessage("go"));
                    f32 jaw[2]{}, brow = 0.0f;
                    u32 opens[2]{};
                    const auto off = [&](ecs::EntityId from, ecs::EntityId to) {
                        const auto& sk = scene.registry().get<SkinnedMeshComponent>(from);
                        const usize eye = 4;
                        const SkeletonAsset& skel = *assets.skeleton(skeleton);
                        const Vec3 d = scene.transform(from).world.transformVector((skel.bones[eye].inverseBindMatrix * sk.boneModelMatrices[eye]).transformVector({ 0, 0, -1 })).normalized();
                        const DVec3 at = scene.transform(from).worldPosition + DVec3(scene.transform(from).world.transformVector(sk.boneModelMatrices[eye].getTranslation()));
                        const Vec3 want = (scene.registry().get<FaceComponent>(to).state.ptr->headAt - at).toFloat().normalized();
                        return std::acos(std::clamp(Vec3::dot(d, want), -1.0f, 1.0f)) / kDeg; };
                    f32 best[2] = { 180, 180 };  // who looks where while the first line is spoken, at best: they glance aside now and then
                    for (u32 line = 0; line < 2; ++line)
                    {
                        bool wasOpen = false;
                        for (u32 i = 0; i < static_cast<u32>(2.2f / dt); ++i)
                        {
                            frame();
                            const f32 w = weight(talker, "jawOpen");
                            if (line == 0 && i > static_cast<u32>(0.8f / dt)) { best[0] = (std::min)(best[0], off(listener, talker)); best[1] = (std::min)(best[1], off(talker, listener)); }
                            jaw[line] = (std::max)(jaw[line], w);
                            brow = (std::max)(brow, weight(talker, "browInnerUp"));
                            if (w > 0.35f && !wasOpen) ++opens[line];
                            if (w > 0.35f) wasOpen = true; else if (w < 0.12f) wasOpen = false;
                        }
                        if (line == 0)
                        {
                            if (best[0] > 5.0f || best[1] > 5.0f) return std::format("the listener looks {:.1f} degrees past the one who speaks, that one {:.1f} past the listener", best[0], best[1]);
                            story.next();
                        }
                    }
                    if (jaw[0] < 0.4f || opens[0] < 3) return std::format("a written line opens the mouth {:.2f} far, {} times", jaw[0], opens[0]);
                    if (jaw[1] < 0.5f || opens[1] < 3 || opens[1] > 5) return std::format("a recorded line opens the mouth {:.2f} far, {} times instead of 4", jaw[1], opens[1]);
                    if (brow < 0.1f) return std::format("the brows stay where they are ({:.2f})", brow);
                    story.next();
                    for (u32 i = 0; i < static_cast<u32>(0.6f / dt); ++i) frame();
                    if (weight(talker, "jawOpen") > 0.02f) return std::string("the mouth goes on after the line");
                    if (dt == 1.0f / 60.0f) said += std::format("written line: mouth opens {} times, up to {:.2f}; recorded: {} times, up to {:.2f}; brows {:.2f}", opens[0], jaw[0], opens[1], jaw[1], brow);
                    // blinks of a minute, and a mask without a skeleton
                    const u32 before = scene.registry().get<FaceComponent>(listener).state.ptr->blinks + scene.registry().get<FaceComponent>(box).state.ptr->blinks;
                    f32 shut = 0.0f, mask = 0.0f;
                    for (u32 i = 0; i < static_cast<u32>(60.0f / dt); ++i) { frame(); shut = (std::max)(shut, weight(listener, "eyeBlinkLeft")); mask = (std::max)(mask, weight(box, "eyeBlinkLeft")); }
                    const u32 blinks = scene.registry().get<FaceComponent>(listener).state.ptr->blinks + scene.registry().get<FaceComponent>(box).state.ptr->blinks - before;
                    if (blinks < 14 || blinks > 60 || shut < 0.9f || mask < 0.9f) return std::format("two faces blink {} times in a minute, {:.2f} and {:.2f} far", blinks, shut, mask);
                    if (dt == 1.0f / 60.0f) said += std::format("; {} blinks of two faces in a minute", blinks);
                    return std::string(); };
                wrong = run();
                story.end();
                rt.end();
                if (!wrong.empty()) return std::format("at {:.0f} frames a second: {}", 1.0f / dt, wrong);
            }
            {   // what it costs: a hundred people who listen to one
                Scene scene;
                for (u32 i = 0; i < 100; ++i)
                {
                    const ecs::EntityId e = scene.createEntity("P");
                    scene.transform(e).position = { static_cast<f64>(i % 10), 0, static_cast<f64>(i / 10) };
                    auto& sk = scene.registry().emplace<SkinnedMeshComponent>(e);
                    sk.skeleton.id = skeleton; sk.useAnimGraph = false;
                    scene.registry().emplace<FaceComponent>(e);
                }
                scene.updateTransforms();
                f64 ms[2]{};
                for (const u32 on : { 1u, 0u })
                {
                    setFacesEnabled(on != 0);
                    for (u32 i = 0; i < 20; ++i) updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
                    (void)speakText(scene, scene.registry().entities()[0], "one two three four five six seven eight nine ten");
                    const auto t0 = std::chrono::steady_clock::now();
                    for (u32 i = 0; i < 60; ++i) updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
                    ms[on] = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count() / 60.0;
                }
                setFacesEnabled(true);
                said += std::format("; 100 faces {:.2f} ms on one thread", ms[1] - ms[0]);
                if (ms[1] - ms[0] > 3.0) return std::format("100 faces cost {:.2f} ms", ms[1] - ms[0]);
            }
            return {};
        }
    }

    std::string checkFaces(AssetDatabase& assets)
    {
        std::string said, wrong = audio::checkVoice();
        if (wrong.empty()) wrong = checkBones();
        if (wrong.empty()) wrong = checkShapes();
        if (wrong.empty()) wrong = checkTalk(assets, said);
        ACH_LOG_INFO("SelfTest", "T26.7: {}", said);
        return wrong;
    }
}
