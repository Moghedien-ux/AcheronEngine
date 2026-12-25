#include <Acheron/Content/Rig.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Fur.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>

namespace acheron::content
{
    namespace
    {
        // A pipe that stands on the ground, with a seam where its texture meets itself, moved by three bones above each other.
        MeshData pipe(f32 radius, f32 from, f32 to, u32 rings, u32 sides)
        {
            MeshData m;
            for (u32 r = 0; r <= rings; ++r)
                for (u32 s = 0; s <= sides; ++s)
                {
                    const f32 y = from + (to - from) * static_cast<f32>(r) / static_cast<f32>(rings);
                    const u32 turn = s == sides ? 0 : s;
                    // Written so that x and -x are the same number: mirrored places have to be found.
                    const f32 a = static_cast<f32>(turn) / static_cast<f32>(sides) * 6.2831853f;
                    const Vec3 n{ std::cos(a), 0.0f, std::sin(a) };
                    Vertex v{};
                    v.position = { n.x * radius, y, n.z * radius };
                    v.normal   = n;
                    v.uv       = { static_cast<f32>(s) / static_cast<f32>(sides), y };
                    m.vertices.push_back(v);
                    SkinWeight w{};
                    const f32 h = std::clamp(y, 0.0f, 1.0f) * 2.0f;
                    const u32 below = h < 1.0f ? 0u : 1u;
                    w.joints[0] = below; w.weights[0] = 1.0f - (h - static_cast<f32>(below));
                    w.joints[1] = below + 1; w.weights[1] = h - static_cast<f32>(below);
                    m.skinWeights.push_back(w);
                }
            for (u32 r = 0; r < rings; ++r)
                for (u32 s = 0; s < sides; ++s)
                {
                    const u32 a = r * (sides + 1) + s, b = a + sides + 1;
                    for (const u32 i : { a, b, a + 1, a + 1, b, b + 1 }) m.indices.push_back(i);
                }
            return m;
        }

        SkeletonAsset bonesOfPipe()
        {
            SkeletonAsset s;
            const auto bone = [&](const char* name, i32 parent, const Vec3& at, const Vec3& model) {
                BoneInfo b{};
                b.name = name; b.parentIndex = parent; b.restPosition = at; b.inverseBindMatrix = Mat4::translation(-model);
                s.bones.push_back(b); };
            bone("Low", -1, { 0, 0, 0 }, { 0, 0, 0 });
            bone("Mid", 0, { 0, 0.5f, 0 }, { 0, 0.5f, 0 });
            bone("Top", 1, { 0, 0.5f, 0 }, { 0, 1.0f, 0 });
            bone("Arm_L", 2, { 0.1f, 0, 0 }, { 0.1f, 1.0f, 0 });
            bone("Arm_R", 2, { -0.1f, 0, 0 }, { -0.1f, 1.0f, 0 });
            return s;
        }

        f32 weightOf(const SkinWeight& w, u32 bone) { f32 s = 0.0f; for (u32 k = 0; k < 4; ++k) if (w.joints[k] == bone) s += w.weights[k]; return s; }
        f32 differ(const SkinWeight& a, const SkinWeight& b) { f32 most = 0.0f; for (u32 j = 0; j < 5; ++j) most = (std::max)(most, std::abs(weightOf(a, j) - weightOf(b, j))); return most; }

        // Every vertex is moved by somebody, as a whole, and a seam moves as one.
        std::string sound(const WeightSurface& s, std::span<const SkinWeight> w)
        {
            for (usize i = 0; i < w.size(); ++i)
            {
                f32 sum = 0.0f;
                for (u32 k = 0; k < 4; ++k) { if (w[i].weights[k] < 0.0f || w[i].joints[k] > 4) return "a weight is negative or of no bone"; sum += w[i].weights[k]; }
                if (std::abs(sum - 1.0f) > 1e-4f) return std::format("the weights of a vertex are {} together", sum);
                if (differ(w[i], w[s.vertex[s.placeOf[i]]]) > 1e-6f) return "the seam would open";
            }
            return {};
        }
    }

    std::string checkRig(AssetDatabase& assets, std::string& report)
    {
        using world::EntityId;
        const std::string skeletonPath = "selftest://rig/bones", bodyPath = "selftest://rig/body", coatPath = "selftest://rig/coat";
        const MeshData bodyData = pipe(0.1f, 0.0f, 1.0f, 40, 32);
        const u64 skeleton = assets.addSkeleton(skeletonPath, bonesOfPipe());
        const SkeletonAsset& bones = *assets.skeleton(skeleton);

        // ---- the file ----
        RigAsset r;
        r.name     = "Self Test";
        r.skeleton = skeletonPath;
        r.path     = "Content/Rigs/selftest.achrig";
        r.sockets.push_back({ "Back", "Top", { 0.0f, 0.1f, -0.2f }, { 0.0f, 90.0f, 0.0f } });
        r.bodies.push_back({ "Mid", { 0, 0, 0 }, { 0, 0.2f, 0 }, 0.3f });
        r.bodies.push_back({ "Low", {}, {}, 0.0f });
        r.groups.push_back({ "Upper", { "Top", "Arm_L", "Arm_R" } });
        {
            RigWeights w;
            w.mesh  = bodyPath;
            w.bones = { "Arm_L", "Gone", "Top" };
            for (const Vertex& v : bodyData.vertices) if (v.position.y > 0.9f) w.points.push_back({ v.position, { 0, 2, 0, 0 }, { 49151, 16384, 0, 0 } });
            r.weights.push_back(std::move(w));
        }
        const std::string text = json::write(writeRig(r), true);
        const auto parsed = JsonValue::parse(text);
        const auto back = parsed ? readRig(*parsed) : std::nullopt;
        if (!back || json::write(writeRig(*back), true) != text) return "a rig is another one after writing and reading";
        const auto refused = [&](std::string_view from, std::string_view to) {
            std::string t = text;
            const usize at = t.find(from);
            if (at == std::string::npos) return false;
            t.replace(at, from.size(), to);
            const auto j = JsonValue::parse(t);
            return !j || !readRig(*j);
        };
        const usize points = text.find("\"points\"");
        const std::string start = text.substr(text.find('"', points + 9) + 1, 12);
        if (!refused("AcheronRig", "AcheronPig") || !refused(start, "!" + start.substr(1)) || !refused(start, start.substr(1)) || !refused("\"Gone\",", "") || !refused("\"Mid\"", "\"Low\"") || !refused(skeletonPath, ""))
            return "a damaged rig was taken";

        // ---- weights, whichever comes first ----
        if (assets.setRig(r) != skeleton) return "the rig found no skeleton";
        const u64 bodyId = assets.addMesh(bodyPath, "Rig Body", bodyData, true);
        const MeshAsset* body = assets.mesh(bodyId);
        const auto topOf = [](const MeshAsset& m) { f32 least = 1.0f; for (usize i = 0; i < m.cpuVertices.size(); ++i) if (m.cpuVertices[i].position.y > 0.9f) least = (std::min)(least, weightOf(m.cpuSkinWeights[i], 3)); return least; };
        if (!body || body->revision != 1 || std::abs(topOf(*body) - 0.75f) > 1e-3f) return std::format("a mesh that came after its rig has weight {} instead of 0.75", body ? topOf(*body) : -1.0f);
        const std::string late = skeletonPath + "/late", lateBody = bodyPath + "/late";
        {
            RigAsset r2 = r;
            r2.skeleton = late;
            r2.path.clear();
            r2.weights[0].mesh = lateBody;
            const u64 m = assets.addMesh(lateBody, "Rig Body 2", bodyData, true);
            (void)assets.setRig(r2);
            if (topOf(*assets.mesh(m)) != 0.0f) return "weights were put on without a skeleton";
            const u64 s = assets.addSkeleton(late, bonesOfPipe());
            if (std::abs(topOf(*assets.mesh(m)) - 0.75f) > 1e-3f) return "a skeleton that came last did not bring the weights";
            r2.weights.clear();  // undo
            (void)assets.setRig(r2);
            if (topOf(*assets.mesh(m)) != 0.0f) return "weights stay after they were taken out of the rig";
            r2.groups = { { "Upper", { "Low" } } };
            (void)assets.setRig(r2);
            std::vector<f32> w1, w2;
            anim::resolveMaskWeights(bones, "Upper", -1, w1);
            anim::resolveMaskWeights(*assets.skeleton(s), "Upper", -1, w2);
            if (w1 != std::vector<f32>{ 0, 0, 1, 1, 1 } || w2 != std::vector<f32>{ 1, 0, 0, 0, 0 }) return "a layer does not find the bone group of its own skeleton";
        }
        {
            const RigWeights d = weightDifference(bodyPath, bones, body->cpuVertices, assets.madeWeights(bodyId), body->cpuSkinWeights);
            const WeightSurface s = weightSurface(body->cpuVertices, body->cpuIndices);
            u32 high = 0;
            for (const Vec3& p : s.place) high += p.y > 0.9f;
            if (d.points.size() != high) return std::format("{} places differ from the model instead of {}", d.points.size(), high);
        }

        // ---- bodies ----
        {
            const auto& c = bodiesOf(assets, *body, skeleton, 0.8f);
            const auto of = [&](u32 j) { return std::find_if(c.begin(), c.end(), [&](const world::BodyCapsule& x) { return x.joint == j; }); };
            if (of(0) != c.end()) return "a bone without a body has one";
            if (of(1) == c.end() || of(1)->radius != 0.3f || (of(1)->b - Vec3{ 0, 0.7f, 0 }).length() > 1e-5f || std::count_if(c.begin(), c.end(), [](const world::BodyCapsule& x) { return x.joint == 1; }) != 1)
                return "a body made by hand is not where it was put";
            RigAsset* e = assets.editRig(skeleton);
            e->bodies.clear();
            assets.rigChanged(skeleton);
            const auto& c2 = bodiesOf(assets, *body, skeleton, 0.8f);
            if (std::none_of(c2.begin(), c2.end(), [](const world::BodyCapsule& x) { return x.joint == 0; })) return "the automatic body did not come back";
        }

        // ---- a socket on a moving character ----
        world::Scene scene;
        const EntityId who = scene.createEntity("Wearer"), skin = scene.createEntity("Skin", who), sword = scene.createEntity("Sword", who), coat = scene.createEntity("Coat", who);
        auto& reg = scene.registry();
        const auto dress = [&](EntityId e, u64 mesh) {
            auto& k = reg.emplace<world::SkinnedMeshComponent>(e);
            k.skeleton.id  = skeleton;
            k.useAnimGraph = false;
            reg.emplace<world::MeshRendererComponent>(e).mesh.id = mesh; };
        dress(skin, bodyId);
        scene.transform(who).position = DVec3(3.0, 0.0, 1.0);
        scene.transform(who).rotation = Quat::fromEulerDegrees({ 0, 90, 0 });
        auto& hang = reg.emplace<world::AttachToBoneComponent>(sword);
        hang.bone     = "Back";
        hang.offset   = { 0.0f, 0.0f, 0.05f };
        hang.gripBone.clear();
        auto bent = std::make_shared<anim::Pose>();
        bent->setRestPose(bones);
        bent->rotations[1] = Quat::fromEulerDegrees({ 40, 0, 0 });
        reg.get<world::SkinnedMeshComponent>(skin).givenPose = bent;
        scene.updateTransforms();
        anim::updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr);
        scene.updateTransforms();
        {
            const Mat4 bone = Mat4::translation({ 0, 0.5f, 0 }) * Mat4::rotation(Quat::fromEulerDegrees({ 40, 0, 0 })) * Mat4::translation({ 0, 0.5f, 0 });
            const Mat4 want = Mat4::translation({ 0, 0, 0.05f }) * Mat4::rotation(Quat::fromEulerDegrees({ 0, 90, 0 })) * Mat4::translation({ 0, 0.1f, -0.2f }) * bone * Mat4::rotation(Quat::fromEulerDegrees({ 0, 90, 0 })) * Mat4::translation({ 3, 0, 1 });
            const Mat4& is = scene.transform(sword).world;
            const f32 off = (is.getTranslation() - want.getTranslation()).length(), turned = (is.transformVector({ 0, 0, 1 }).normalized() - want.transformVector({ 0, 0, 1 }).normalized()).length();
            if (off > 1e-3f || turned > 1e-3f) return std::format("a sword in a socket is {:.4f} m and {:.4f} off", off, turned);
        }

        // ---- the brush ----
        const WeightSurface surface = weightSurface(body->cpuVertices, body->cpuIndices);
        const std::vector<i32> mirror = mirrorBones(bones);
        if (mirror != std::vector<i32>{ 0, 1, 2, 4, 3 }) return "left and right bones do not find each other";
        if (std::count(surface.mirror.begin(), surface.mirror.end(), ~0u) != 0) return "a place has nothing on the other side";
        std::vector<Vec3> pose;
        for (const Vertex& v : body->cpuVertices) pose.push_back(v.position);
        const std::vector<SkinWeight> made(assets.madeWeights(bodyId).begin(), assets.madeWeights(bodyId).end());
        std::vector<SkinWeight> w = made;
        const Vec3 at{ 0.1f, 0.6f, 0.0f };   // on the seam
        WeightBrush brush{ 3, 0.08f, 1.0f, 0.5f, false, true };
        for (u32 i = 0; i < 12; ++i) if (!brushWeights(surface, bones, mirror, pose, at, brush, w)) return "the brush did nothing";
        if (std::string wrong = sound(surface, w); !wrong.empty()) return "after painting " + wrong;
        for (usize i = 0; i < w.size(); ++i)
        {
            const Vec3 p = body->cpuVertices[i].position;
            const f32 d = (std::min)((p - at).length(), (p - Vec3{ -at.x, at.y, at.z }).length());
            const f32 painted = weightOf(w[i], p.x > 0 ? 3u : 4u);
            if (d < 0.02f && painted < 0.95f) return std::format("the middle of the brush only got {}", painted);
            if (d > 0.081f && differ(w[i], made[i]) > 1e-6f) return "the brush reaches too far";
            const u32 m = surface.mirror[surface.placeOf[i]];
            if (std::abs(weightOf(w[i], 3) - weightOf(w[surface.vertex[m]], 4)) > 1e-5f) return "the other side got other weights";
        }
        // Taking the only bone away gives the place to the bones around it.
        std::vector<SkinWeight> one(w.size());
        for (SkinWeight& x : one) { x = {}; x.joints[0] = 3; }
        brush = { 3, 0.05f, 0.0f, 1.0f, false, false };
        (void)brushWeights(surface, bones, mirror, pose, at, brush, one);
        if (std::string wrong = sound(surface, one); !wrong.empty()) return "after erasing " + wrong;
        if (weightOf(one[surface.vertex[surface.placeOf[0]]], 3) != 1.0f) return "erasing reached the ground";
        // Smoothing takes a jump away.
        const auto roughest = [&](const std::vector<SkinWeight>& x) {
            f32 most = 0.0f;
            for (u32 p = 0; p < surface.place.size(); ++p) for (u32 i = surface.firstNeighbour[p]; i < surface.firstNeighbour[p + 1]; ++i) most = (std::max)(most, differ(x[surface.vertex[p]], x[surface.vertex[surface.neighbour[i]]]));
            return most; };
        std::vector<SkinWeight> hard(w.size());
        for (usize i = 0; i < hard.size(); ++i) { hard[i] = {}; hard[i].joints[0] = body->cpuVertices[i].position.y > 0.5f ? 1u : 0u; }
        brush = { -1, 5.0f, 0.0f, 1.0f, true, false };
        const f32 rough = roughest(hard);
        for (u32 i = 0; i < 20; ++i) (void)brushWeights(surface, bones, mirror, pose, { 0, 0.5f, 0 }, brush, hard);
        if (std::string wrong = sound(surface, hard); !wrong.empty()) return "after smoothing " + wrong;
        if (rough != 1.0f || roughest(hard) > 0.25f) return std::format("smoothing left a jump of {}", roughest(hard));

        // ---- a garment with broken weights gets those of the body ----
        MeshData coatData = pipe(0.115f, 0.25f, 0.75f, 17, 23);
        const std::vector<SkinWeight> right = coatData.skinWeights;
        for (SkinWeight& x : coatData.skinWeights) { x = {}; x.joints[0] = 4; }
        const u64 coatId = assets.addMesh(coatPath, "Rig Coat", coatData, false);
        const MeshAsset* cloth = assets.mesh(coatId);
        std::vector<SkinWeight> repaired = cloth->cpuSkinWeights;
        const u32 found = copyWeights(body->cpuVertices, body->cpuIndices, made, cloth->cpuVertices, repaired, 0.05f);
        f32 worst = 0.0f;
        for (usize i = 0; i < repaired.size(); ++i) worst = (std::max)(worst, differ(repaired[i], right[i]));
        if (found != 18 * 23 || worst > 0.02f) return std::format("a garment got weights {} away from the body's at {} places", worst, found);
        if (copyWeights(body->cpuVertices, body->cpuIndices, made, cloth->cpuVertices, repaired, 0.005f) != 0) return "weights were copied from too far away";
        {
            // The same with the brush, only where it paints.
            const WeightSurface part = weightSurface(cloth->cpuVertices, cloth->cpuIndices);
            std::vector<Vec3> where;
            for (const Vertex& v : cloth->cpuVertices) where.push_back(v.position);
            std::vector<SkinWeight> now = cloth->cpuSkinWeights;
            WeightBrush copy{ -1, 0.15f, 1.0f, 0.5f };
            copy.towards = repaired;
            const Vec3 spot{ 0.115f, 0.5f, 0.0f };
            for (u32 i = 0; i < 60; ++i) (void)brushWeights(part, bones, mirror, where, spot, copy, now);
            for (usize i = 0; i < now.size(); ++i)
            {
                const f32 d = (where[i] - spot).length();
                if (d < 0.08f && differ(now[i], repaired[i]) > 1e-4f) return "the copying brush does not reach the weights of the other skin";
                if (d < 0.05f && std::memcmp(&now[i], &repaired[i], sizeof(SkinWeight)) != 0) return "the copying brush never gets all the way";  // back to the model means no correction is left
                if (d > 0.151f && differ(now[i], cloth->cpuSkinWeights[i]) > 0.0f) return "the copying brush changed something it did not touch";
            }
            // A garment that leaves the body slowly: no tear where the copy ends.
            std::vector<Vertex> flared = cloth->cpuVertices;
            for (Vertex& v : flared) v.position += Vec3{ v.position.x, 0, v.position.z } * ((0.75f - v.position.y) * 1.8f);
            std::vector<SkinWeight> soft = cloth->cpuSkinWeights;
            const u32 near_ = copyWeights(body->cpuVertices, body->cpuIndices, made, flared, soft, 0.05f);
            f32 step = 0.0f;
            for (usize t = 0; t + 2 < cloth->cpuIndices.size(); t += 3)
                for (u32 k = 0; k < 3; ++k) step = (std::max)(step, differ(soft[cloth->cpuIndices[t + k]], soft[cloth->cpuIndices[t + (k + 1) % 3]]));
            if (near_ == 0 || near_ >= 18 * 23 || step > 0.5f) return std::format("copied weights end with a step of {:.2f} ({} places)", step, near_);
        }

        // ---- clothes hide the skin below ----
        dress(coat, coatId);
        auto& worn = reg.emplace<world::EquipmentComponent>(coat);
        world::updateEquipment(scene, assets, true);
        const auto& shows = reg.get<world::MeshRendererComponent>(skin);
        const MeshAsset* less = assets.mesh(shows.shown);
        if (!less || world::bodyOfCovered(less->path) != bodyId) return "a coat hides nothing";
        const u32 all = body->lods[0].indexCount / 3, left = less->lods[0].indexCount / 3;
        f32 lowest = 1e9f, highest = -1e9f;   // the edge of the hole
        for (const Vertex& v : less->cpuVertices) { if (v.position.y < 0.5f) lowest = lowest > 1e8f ? v.position.y : (std::max)(lowest, v.position.y); else highest = highest < -1e8f ? v.position.y : (std::min)(highest, v.position.y); }
        if (left >= all || left < all / 2 || lowest < 0.27f || lowest > 0.36f || highest > 0.73f || highest < 0.64f) return std::format("the hole under a coat from 0.25 to 0.75 goes from {:.3f} to {:.3f}, {} of {} triangles are left", lowest, highest, left, all);
        if (bodiesOf(assets, *assets.mesh(shows.mesh.id), skeleton, 0.8f).empty()) return "the covered body cannot be hit";
        const u64 first = shows.shown;
        worn.depth = 0.01f;   // the skin lies 0.015 below
        world::updateEquipment(scene, assets, true);
        if (shows.shown != 0) return "skin is hidden that lies deeper than asked";
        worn.hideCovered = false;
        worn.hides       = "Upper";
        world::updateEquipment(scene, assets, true);
        less = assets.mesh(shows.shown);
        if (!less) return "a bone group is not hidden";
        for (const Vertex& v : less->cpuVertices) if (v.position.y > 0.83f) return "part of a hidden bone group is still there";
        worn.hideCovered = true;
        worn.hides.clear();
        worn.depth = 0.04f;
        world::updateEquipment(scene, assets, false);
        if (shows.shown != first) return "the same clothes made another mesh";
        reg.get<world::MeshRendererComponent>(coat).visible = false;
        world::updateEquipment(scene, assets, true);
        if (shows.shown != 0) return "clothes that were taken off still hide the skin";

        // ---- how long it takes on a body of a game's size ----
        const MeshData big = pipe(0.1f, 0.0f, 1.0f, 400, 120);
        const auto t0 = std::chrono::steady_clock::now();
        const WeightSurface bigSurface = weightSurface(big.vertices, big.indices);
        const auto t1 = std::chrono::steady_clock::now();
        std::vector<Vec3> bigPose;
        for (const Vertex& v : big.vertices) bigPose.push_back(v.position);
        std::vector<SkinWeight> bigWeights = big.skinWeights;
        const auto t2 = std::chrono::steady_clock::now();
        brush = { 3, 0.05f, 1.0f, 0.5f, false, true };
        for (u32 i = 0; i < 10; ++i) (void)brushWeights(bigSurface, bones, mirror, bigPose, at, brush, bigWeights);
        const auto t3 = std::chrono::steady_clock::now();
        const auto ms = [](auto a, auto b) { return std::chrono::duration<f64, std::milli>(b - a).count(); };
        report = std::format("{} vertices: ready to paint in {:.1f} ms, a stroke of the brush {:.2f} ms", big.vertices.size(), ms(t0, t1), ms(t2, t3) / 10.0);
        return {};
    }
}
