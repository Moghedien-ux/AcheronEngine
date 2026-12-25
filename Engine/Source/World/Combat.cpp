#include <Acheron/World/Combat.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <unordered_map>

namespace acheron::world
{
    using content::AnimClipAsset;
    using content::AssetDatabase;
    using content::SkeletonAsset;

    namespace
    {
        // The skinned meshes of a character, not those of somebody who hangs on it.
        template <typename F>
        void eachMesh(Scene& scene, EntityId character, F&& fn)
        {
            if (!scene.isValid(character)) return;
            const auto visit = [&](auto&& self, EntityId e) -> void {
                if (auto* s = scene.registry().tryGet<SkinnedMeshComponent>(e)) fn(e, *s);
                for (const EntityId c : scene.childrenOf(e)) if (!scene.registry().has<CharacterControllerComponent>(c)) self(self, c); };
            visit(visit, character);
        }

        // The mesh whose bones an entity means: the nearest above it, or next to one of those.
        EntityId meshFor(const Scene& scene, EntityId e)
        {
            for (EntityId p = scene.parentOf(e); scene.isValid(p); p = scene.parentOf(p))
            {
                if (scene.registry().has<SkinnedMeshComponent>(p)) return p;
                for (const EntityId c : scene.childrenOf(p)) if (c != e && scene.registry().has<SkinnedMeshComponent>(c) && !scene.registry().has<ClothComponent>(c)) return c;
            }
            return ecs::kNullEntity;
        }

        Mat4 offsetOf(const AttachToBoneComponent& a) { return Mat4::trs(a.offset, Quat::fromEulerDegrees(a.rotation), { 1, 1, 1 }); }

        void closestOnSegments(const Vec3& p1, const Vec3& q1, const Vec3& p2, const Vec3& q2, f32& s, f32& t)
        {
            const Vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
            const f32 a = (std::max)(d1.lengthSq(), 1e-9f), e = (std::max)(d2.lengthSq(), 1e-9f), b = Vec3::dot(d1, d2), c = Vec3::dot(d1, r), f = Vec3::dot(d2, r);
            const f32 denom = a * e - b * b;
            s = denom > 1e-7f * a * e ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
            t = std::clamp((b * s + f) / e, 0.0f, 1.0f);
            s = std::clamp((b * t - c) / a, 0.0f, 1.0f);
        }

        struct Limb { EntityId character; const std::string* bone; DVec3 a, b; f32 radius; };
    }

    Quat rotationOf(const Mat4& m)
    {
        const Vec3 x = m.transformVector({ 1, 0, 0 }).normalized(), y = m.transformVector({ 0, 1, 0 }).normalized(), z = m.transformVector({ 0, 0, 1 }).normalized();
        const f32 trace = x.x + y.y + z.z;
        Quat q{};
        if (trace > 0.0f)      { const f32 s = std::sqrt(trace + 1.0f) * 2.0f;             q = { (y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s }; }
        else if (x.x > y.y && x.x > z.z) { const f32 s = std::sqrt(1.0f + x.x - y.y - z.z) * 2.0f; q = { 0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s }; }
        else if (y.y > z.z)    { const f32 s = std::sqrt(1.0f + y.y - x.x - z.z) * 2.0f;   q = { (y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s }; }
        else                   { const f32 s = std::sqrt(1.0f + z.z - x.x - y.y) * 2.0f;   q = { (z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s }; }
        return q.normalized();
    }

    EntityId characterOf(const Scene& scene, EntityId e)
    {
        EntityId top = e;
        for (EntityId p = e; scene.isValid(p); p = scene.parentOf(p))
        {
            if (scene.registry().has<CharacterControllerComponent>(p)) return p;
            top = p;
        }
        return top;
    }

    // ---- layers -----------------------------------------------------------------------------------------------------
    u32 playLayer(Scene& scene, AssetDatabase& assets, EntityId character, u64 clip, const PlayOptions& o)
    {
        if (!assets.animClip(clip) && !loadBuiltinCreature(assets, clip)) return 0;
        static u32 counter = 0;
        if (++counter == 0) ++counter;
        bool any = false;
        eachMesh(scene, character, [&](EntityId, SkinnedMeshComponent& s) {
            const SkeletonAsset* skel = assets.skeleton(s.skeleton.id);
            if (!skel) return;
            AnimLayer l;
            l.clip = clip; l.slot = o.slot; l.id = counter; l.rate = (std::max)(o.rate, 0.0f); l.stays = o.stays;
            l.bone = o.bone.empty() ? -1 : skel->findBone(std::string(o.bone));
            if (!o.bone.empty() && l.bone < 0) return;
            l.fadeIn = (std::max)(o.fadeIn, 1e-3f); l.fadeOut = (std::max)(o.fadeOut, 1e-3f);
            for (AnimLayer& old : s.layers) if (old.slot == l.slot) old.leaving = true;
            // Actions lie on top of stances.
            const auto at = l.slot == AnimLayer::Stance ? std::find_if(s.layers.begin(), s.layers.end(), [](const AnimLayer& x) { return x.slot == AnimLayer::Action; }) : s.layers.end();
            s.layers.insert(at, l);
            any = true;
        });
        return any ? counter : 0;
    }

    void stopLayer(Scene& scene, EntityId character, AnimLayer::Slot slot, f32 fadeOut)
    {
        eachMesh(scene, character, [&](EntityId, SkinnedMeshComponent& s) {
            for (AnimLayer& l : s.layers) if (l.slot == slot && !l.leaving) { l.leaving = true; l.fadeOut = (std::max)(fadeOut, 1e-3f); } });
    }

    const AnimLayer* playingLayer(const Scene& scene, EntityId character, AnimLayer::Slot slot)
    {
        const AnimLayer* found = nullptr;
        eachMesh(const_cast<Scene&>(scene), character, [&](EntityId, SkinnedMeshComponent& s) {
            if (!found) for (const AnimLayer& l : s.layers) if (l.slot == slot && !l.leaving) found = &l; });
        return found;
    }

    void advanceLayers(SkinnedMeshComponent& mesh, const AssetDatabase& assets, f32 step)
    {
        if (AnimJolt& j = mesh.jolt; j.bone >= 0 && step > 0.0f)
        {
            constexpr f32 kStiff = 190.0f, kDamp = 17.0f;
            for (f32 left = (std::min)(step, 0.1f); left > 0.0f; left -= 1.0f / 120.0f)  // small steps: the same at any frame rate
            {
                const f32 h = (std::min)(left, 1.0f / 120.0f);
                j.speed += (j.angle * -kStiff - j.speed * kDamp) * h;
                j.angle += j.speed * h;
            }
            if (j.angle.lengthSq() < 1e-7f && j.speed.lengthSq() < 1e-4f) j = {};
        }
        if (mesh.layers.empty()) return;
        for (AnimLayer& l : mesh.layers)
        {
            const AnimClipAsset* clip = assets.animClip(l.clip);
            const f32 length = clip ? (std::max)(clip->duration, 1e-3f) : 1e-3f;
            const f32 was = l.time;
            if (step <= 0.0f) { l.before = l.time; continue; }
            l.before = was == 0.0f && l.weight == 0.0f ? -1e-3f : was;  // an event at the very beginning counts too
            l.time += step * l.rate;
            if (clip && clip->looping) { if (l.time >= length) { const f32 turns = std::floor(l.time / length) * length; l.time -= turns; l.before -= turns; } }
            else if (!l.stays && l.time >= length - l.fadeOut * l.rate) l.leaving = true;
            l.time = (std::min)(l.time, length);
        }
        for (usize i = 0; i < mesh.layers.size(); ++i)
        {
            AnimLayer& l = mesh.layers[i];
            if (!l.leaving) { l.weight = (std::min)(1.0f, l.weight + step / l.fadeIn); continue; }
            // While something takes over the same bones, the old one waits below it: fading both would show the pose under them.
            const AnimLayer* next = nullptr;
            for (usize k = i + 1; k < mesh.layers.size(); ++k)
                if (mesh.layers[k].slot == l.slot && mesh.layers[k].bone == l.bone && mesh.layers[k].maskName == l.maskName && !mesh.layers[k].leaving) next = &mesh.layers[k];
            if (next) { if (next->weight >= 1.0f) l.weight = 0.0f; }
            else l.weight -= step / l.fadeOut;
        }
        if (step > 0.0f) std::erase_if(mesh.layers, [](const AnimLayer& l) { return l.leaving && l.weight <= 0.0f; });
    }

    bool layerCrossed(const AnimLayer& l, const AnimClipAsset& clip, f32 time)
    {
        return (time > l.before && time <= l.time) || (clip.looping && time - clip.duration > l.before && time - clip.duration <= l.time);
    }

    bool windowOpen(const AnimClipAsset& clip, std::string_view window, f32 before, f32 time)
    {
        for (usize i = 0; i < clip.events.size(); ++i)
        {
            const content::AnimEvent& s = clip.events[i];
            if (s.name.size() != window.size() + 6 || !s.name.starts_with(window) || !s.name.ends_with("_start")) continue;
            f32 end = clip.duration;
            for (const content::AnimEvent& e : clip.events)
                if (e.time > s.time && e.time < end && e.name.size() == window.size() + 4 && e.name.starts_with(window) && e.name.ends_with("_end")) end = e.time;
            if (time >= s.time && before < end) return true;  // also when a slow frame jumps over all of it
        }
        return false;
    }

    // ---- reactions --------------------------------------------------------------------------------------------------
    void holdStill(Scene& scene, EntityId character, f32 seconds)
    {
        if (!scene.isValid(character)) return;
        if (auto* cc = scene.registry().tryGet<CharacterControllerComponent>(character)) cc->hold = (std::max)(cc->hold, seconds);
        eachMesh(scene, character, [&](EntityId, SkinnedMeshComponent& s) { s.hold = (std::max)(s.hold, seconds); });
    }

    void joltBone(Scene& scene, const AssetDatabase& assets, EntityId character, std::string_view bone, const Vec3& direction, f32 degrees)
    {
        if (!scene.isValid(character)) return;
        Vec3 way = scene.transform(character).rotation.conjugate().rotate(direction);
        way.y *= 0.4f;
        const Vec3 axis = Vec3::cross({ 0, 1, 0 }, way);  // what is above goes where the blow goes
        if (axis.lengthSq() < 1e-6f) return;
        eachMesh(scene, character, [&](EntityId, SkinnedMeshComponent& s) {
            const SkeletonAsset* skel = assets.skeleton(s.skeleton.id);
            const i32 b = skel ? skel->findBone(std::string(bone)) : -1;
            if (b < 0) return;
            if (s.jolt.bone != b) s.jolt.angle = s.jolt.angle * 0.5f;
            s.jolt.bone  = b;
            s.jolt.speed += axis.normalized() * (degrees * kDegToRad * 24.0f);  // the spring lets about this much of it through
        });
    }

    // ---- things on bones --------------------------------------------------------------------------------------------
    void gripAttachments(Scene& scene, const AssetDatabase& assets)
    {
        auto& reg = scene.registry();
        static thread_local std::vector<EntityId> had;  // only meshes that had one are looked at
        for (const EntityId e : had) if (scene.isValid(e)) if (auto* s = reg.tryGet<SkinnedMeshComponent>(e)) s->grips.clear();
        had.clear();
        reg.each<AttachToBoneComponent>([&](EntityId e, const AttachToBoneComponent& a) {
            if (a.gripBone.empty() || a.gripWeight <= 0.0f || reg.has<RigidBodyComponent>(e)) return;
            const EntityId mesh = meshFor(scene, e);
            const SkeletonAsset* skel = scene.isValid(mesh) ? assets.skeleton(reg.get<SkinnedMeshComponent>(mesh).skeleton.id) : nullptr;
            if (!skel) return;
            AnimGrip g;
            g.hand   = skel->findBone(a.gripBone);
            const content::RigPlace place = content::findPlace(*skel, assets.rig(skel->id), a.bone);
            g.holder = place.bone;
            const Mat4 m = offsetOf(a) * place.offset;
            g.point  = m.transformPoint(a.gripPoint);
            g.along  = m.transformVector({ 0, 1, 0 });
            g.axis   = a.gripAxis;
            g.palm   = a.gripPalm;
            g.weight = std::clamp(a.gripWeight, 0.0f, 1.0f);
            if (g.hand < 0 || g.holder < 0) return;
            eachMesh(scene, characterOf(scene, mesh), [&](EntityId part, SkinnedMeshComponent& s) { if (s.skeleton.id == skel->id) { s.grips.push_back(g); had.push_back(part); } });
        });
    }

    void placeAttachments(Scene& scene, const AssetDatabase& assets)
    {
        auto& reg = scene.registry();
        reg.each<AttachToBoneComponent>([&](EntityId e, const AttachToBoneComponent& a) {
            if (reg.has<RigidBodyComponent>(e)) return;  // it was dropped: physics has it now
            const EntityId mesh = meshFor(scene, e);
            if (!scene.isValid(mesh)) return;
            const auto& s = reg.get<SkinnedMeshComponent>(mesh);
            const SkeletonAsset* skel = assets.skeleton(s.skeleton.id);
            const content::RigPlace place = skel ? content::findPlace(*skel, assets.rig(skel->id), a.bone) : content::RigPlace{};  // T23.3: a socket or a bone
            const i32 bone = place.bone;
            if (bone < 0 || static_cast<usize>(bone) >= s.boneModelMatrices.size()) return;
            // Up from the mesh to the first entity above both, down again to the parent: no big world coordinates.
            const EntityId parent = scene.parentOf(e);
            Mat4 up = Mat4::identity(), down = Mat4::identity();
            EntityId common = mesh;
            for (; scene.isValid(common) && common != parent && !scene.isAncestor(common, parent); common = scene.parentOf(common)) up = up * scene.transform(common).local();
            for (EntityId p = parent; scene.isValid(p) && p != common; p = scene.parentOf(p)) down = down * scene.transform(p).local();
            const Mat4 local = offsetOf(a) * place.offset * s.boneModelMatrices[static_cast<usize>(bone)] * up * down.inverse();
            TransformComponent& tr = scene.transform(e);
            tr.position = DVec3(local.getTranslation());
            tr.rotation = rotationOf(local);
        });
    }

    // ---- hits -------------------------------------------------------------------------------------------------------
    void updateHits(Scene& scene, const AssetDatabase& assets, std::vector<HitEvent>& out)
    {
        auto& reg = scene.registry();
        struct Open { EntityId e; EntityId owner; HitVolumeComponent* volume; DVec3 a0, b0, a1, b1; f32 radius; };
        static thread_local std::vector<Open> open;
        open.clear();
        reg.each<HitVolumeComponent>([&](EntityId e, HitVolumeComponent& v) {
            const TransformComponent& tr = scene.transform(e);
            const DVec3 a = tr.worldPosition + DVec3(tr.world.transformVector(v.from)), b = tr.worldPosition + DVec3(tr.world.transformVector(v.to));
            const EntityId owner = characterOf(scene, e);
            u32 play = v.always ? 1u : 0u;
            if (!v.always)
                eachMesh(scene, owner, [&](EntityId, SkinnedMeshComponent& s) {
                    if (play) return;
                    for (const AnimLayer& l : s.layers)
                        if (const AnimClipAsset* c = l.leaving || l.slot != AnimLayer::Action ? nullptr : assets.animClip(l.clip); c && windowOpen(*c, v.window, l.before, l.time)) play = l.id;
                });
            if (play == 0 || play != v.run.play) v.run.done.clear();
            const bool was = v.run.placed;
            const DVec3 a0 = was ? v.run.a : a, b0 = was ? v.run.b : b;
            v.run.play = play;
            v.run.open = play != 0;
            v.run.placed = true;
            v.run.a = a;
            v.run.b = b;
            const Vec3 x = tr.world.transformVector({ 1, 0, 0 });
            if (v.run.open && (a - a0).lengthSq() < 100.0) open.push_back({ e, owner, &v, a0, b0, a, b, v.radius * x.length() });  // farther: it was put somewhere else
        });
        // T16.6: the limbs of a mesh are worked out when somebody with it appears (25 ms for a creature), not at the first swing.
        static thread_local std::vector<u64> known;
        reg.each<HurtBodyComponent, SkinnedMeshComponent>([&](EntityId e, const HurtBodyComponent&, const SkinnedMeshComponent& s) {
            const auto* mr = reg.tryGet<MeshRendererComponent>(e);
            const u64 key = mr ? mr->mesh.id ^ (s.skeleton.id * 0x9E3779B97F4A7C15ull) : 0;
            if (key == 0 || std::find(known.begin(), known.end(), key) != known.end()) return;
            const content::MeshAsset* mesh = assets.mesh(mr->mesh.id);
            if (!mesh || mesh->cpuSkinWeights.empty() || !assets.skeleton(s.skeleton.id)) return;
            known.push_back(key);
            (void)content::bodiesOf(assets, *mesh, s.skeleton.id, 0.7f);
        });
        if (open.empty()) return;

        // Everybody's limbs, once for all volumes.
        static thread_local std::vector<Limb> limbs;
        limbs.clear();
        static thread_local std::vector<EntityId> withLimbs;
        withLimbs.clear();
        const auto close = [&](const DVec3& p, f32 reach) {
            for (const Open& o : open) if ((p - o.a1).lengthSq() < static_cast<f64>(reach + (o.b1 - o.a1).length() + (o.a1 - o.a0).length()) * (reach + (o.b1 - o.a1).length() + (o.a1 - o.a0).length())) return true;
            return false; };
        reg.each<HurtBodyComponent, SkinnedMeshComponent>([&](EntityId e, const HurtBodyComponent& h, const SkinnedMeshComponent& own) {
            const SkinnedMeshComponent& s = anim::poseShown(scene, own);  // T26.12
            const EntityId who = characterOf(scene, e);
            withLimbs.push_back(who);  // also when switched off: then it cannot be hit at all
            const TransformComponent& tr = scene.transform(e);
            if (!h.enabled || !close(tr.worldPosition, 4.0f)) return;
            const auto* mr = reg.tryGet<MeshRendererComponent>(e);
            const content::MeshAsset* mesh = mr ? assets.mesh(mr->mesh.id) : nullptr;
            const SkeletonAsset* skel = assets.skeleton(s.skeleton.id);
            if (!mesh || !skel || mesh->cpuSkinWeights.empty()) return;
            const f32 scale = tr.world.transformVector({ 0, 1, 0 }).length();
            for (const BodyCapsule& c : content::bodiesOf(assets, *mesh, s.skeleton.id, 0.7f))
            {
                if (c.joint >= s.skinMatrices.size() || c.joint >= skel->bones.size()) continue;
                const Mat4& m = s.skinMatrices[c.joint];
                limbs.push_back({ who, &skel->bones[c.joint].name, tr.worldPosition + DVec3(tr.world.transformVector(m.transformPoint(c.a))),
                                  tr.worldPosition + DVec3(tr.world.transformVector(m.transformPoint(c.b))), (c.radius + h.inflate) * scale });
            }
        });
        static const std::string kNoBone;
        reg.each<CharacterControllerComponent>([&](EntityId e, const CharacterControllerComponent& cc) {
            if (std::find(withLimbs.begin(), withLimbs.end(), e) != withLimbs.end()) return;
            const DVec3 p = scene.transform(e).worldPosition;
            limbs.push_back({ e, &kNoBone, p + DVec3(Vec3{ 0, cc.radius, 0 }), p + DVec3(Vec3{ 0, (std::max)(cc.height - cc.radius, cc.radius), 0 }), cc.radius });
        });

        struct Contact { EntityId target; const std::string* bone; f32 when; DVec3 point; Vec3 direction; };
        static thread_local std::vector<Contact> contacts;
        static thread_local std::vector<physics::RayHit> hits;
        for (const Open& o : open)
        {
            contacts.clear();
            const Vec3 moved = ((o.a1 - o.a0 + o.b1 - o.b0) * 0.5).toFloat();
            const f32 way = static_cast<f32>((std::max)((o.a1 - o.a0).length(), (o.b1 - o.b0).length()));
            const u32 steps = std::clamp(static_cast<u32>(std::ceil(way / (std::max)(o.radius, 0.01f))), 1u, 32u);
            const Vec3 ahead = scene.isValid(o.owner) ? scene.transform(o.owner).world.transformVector({ 0, 0, 1 }).normalized() : Vec3{ 0, 0, 1 };
            for (const Limb& l : limbs)
            {
                if (l.character == o.owner) continue;
                const Vec3 a0 = (o.a0 - l.a).toFloat(), b0 = (o.b0 - l.a).toFloat(), a1 = (o.a1 - l.a).toFloat(), b1 = (o.b1 - l.a).toFloat(), tip = (l.b - l.a).toFloat();
                const f32 touch = o.radius + l.radius;
                // Far apart: nothing of the way can touch.
                const f32 reach = touch + way + ((b0 - a0).length() + tip.length()) * 0.5f;
                if (((a0 + b0) * 0.5f - tip * 0.5f).lengthSq() > reach * reach) continue;
                for (u32 k = 0; k <= steps; ++k)
                {
                    const f32 t = static_cast<f32>(k) / static_cast<f32>(steps);
                    const Vec3 a = Vec3::lerp(a0, a1, t), b = Vec3::lerp(b0, b1, t);
                    f32 u = 0.0f, w = 0.0f;
                    closestOnSegments(a, b, {}, tip, u, w);
                    const Vec3 mine = a + (b - a) * u, its = tip * w, d = mine - its;
                    if (d.lengthSq() >= touch * touch) continue;
                    const f32 far01 = d.length();
                    Contact c{ l.character, l.bone, t, l.a + DVec3(its + (far01 > 1e-4f ? d / far01 : -ahead) * l.radius), Vec3::lerp(a1 - a0, b1 - b0, u) };
                    const auto same = std::find_if(contacts.begin(), contacts.end(), [&](const Contact& x) { return x.target == c.target; });
                    if (same == contacts.end()) contacts.push_back(c);
                    else if (c.when < same->when) *same = c;
                    break;
                }
            }
            hits.clear();
            physics::SimPhysics::sweepCapsule(scene, o.a0, o.b0, o.a1, o.b1, o.radius, o.owner, hits);
            for (const physics::RayHit& h : hits) contacts.push_back({ h.entity, &kNoBone, h.distance, DVec3(h.point), moved });
            if (o.volume->hitsGround)
                for (const DVec3& p : { o.b1, o.a1 })
                {
                    f32 ground = 0.0f;
                    Vec3 n{ 0, 1, 0 };
                    if (!groundFor(scene, { p.x, (std::max)(o.a0.y, p.y), p.z }, ground, n)) ground = 0.0f;
                    if (p.y - o.radius > ground) continue;
                    contacts.push_back({ ecs::kNullEntity, &kNoBone, 1.0f, { p.x, ground, p.z }, moved });
                    break;
                }
            std::stable_sort(contacts.begin(), contacts.end(), [](const Contact& a, const Contact& b) { return a.when < b.when; });
            for (const Contact& c : contacts)
            {
                auto& done = o.volume->run.done;
                if (std::find(done.begin(), done.end(), c.target) != done.end()) continue;
                done.push_back(c.target);
                out.push_back({ o.e, c.target, *c.bone, c.point, c.direction.lengthSq() > 1e-8f ? c.direction.normalized() : ahead });
            }
        }
    }

    // ---- attributes -------------------------------------------------------------------------------------------------
    AttributesComponent* attributesOf(Scene& scene, EntityId e)
    {
        for (; scene.isValid(e); e = scene.parentOf(e)) if (auto* a = scene.registry().tryGet<AttributesComponent>(e)) return a;
        return nullptr;
    }

    std::string readAttributes(AttributesComponent& a)
    {
        if (a.run.parsed == a.list && !a.list.empty()) return {};
        a.run.parsed = a.list;
        std::string problem;
        std::vector<AttributesComponent::Attribute> now;
        std::string_view rest = a.list;
        while (!rest.empty())
        {
            const usize end = rest.find(';');
            std::string_view part = rest.substr(0, end);
            rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
            std::vector<std::string> words;
            for (usize i = 0; i < part.size();)
            {
                while (i < part.size() && part[i] == ' ') ++i;
                const usize from = i;
                while (i < part.size() && part[i] != ' ') ++i;
                if (i > from) words.emplace_back(part.substr(from, i - from));
            }
            if (words.empty()) continue;
            const auto number = [&](const std::string& w, f32& v) { char* stop = nullptr; v = std::strtof(w.c_str(), &stop); return stop != w.c_str() && *stop == 0; };
            AttributesComponent::Attribute x;
            x.name = words[0];
            bool good = words.size() >= 2 && number(words[1], x.most);
            usize i = 2;
            if (good && i < words.size() && (words[i][0] == '+' || words[i][0] == '-')) good = number(words[i++], x.perSecond);
            if (good && i + 1 < words.size() && words[i] == "after") { good = number(words[i + 1], x.after); i += 2; }
            if (!good || i != words.size()) { problem = "'" + std::string(part) + "' should read like: stamina 60 +20 after 0.8"; continue; }
            x.value = x.most;
            for (const auto& old : a.run.attributes) if (old.name == x.name) x.value = old.most > 0.0f ? old.value / old.most * x.most : x.most;
            now.push_back(std::move(x));
        }
        a.run.attributes = std::move(now);
        return problem;
    }

    namespace
    {
        AttributesComponent::Attribute* find(AttributesComponent& a, std::string_view name)
        {
            (void)readAttributes(a);
            for (auto& x : a.run.attributes) if (x.name == name) return &x;
            return nullptr;
        }
    }

    f32 attributeValue(AttributesComponent& a, std::string_view name, f32 fallback)
    {
        const auto* x = find(a, name);
        if (!x) return fallback;
        f32 add = 0.0f, multiply = 1.0f;
        for (const auto& e : a.run.effects) if (e.attribute == name) { add += e.add; multiply *= e.multiply; }
        return (x->value + add) * multiply;
    }

    f32 attributeMost(AttributesComponent& a, std::string_view name) { const auto* x = find(a, name); return x ? x->most : 0.0f; }

    f32 changeAttribute(AttributesComponent& a, std::string_view name, f32 by)
    {
        auto* x = find(a, name);
        if (!x) return 0.0f;
        const f32 before = x->value;
        x->value = std::clamp(before + by, 0.0f, x->most);
        if (by < 0.0f) x->rest = x->after;
        return x->value - before;
    }

    void addEffect(AttributesComponent& a, AttributesComponent::Effect effect)
    {
        (void)removeEffect(a, effect.name);
        a.run.effects.push_back(std::move(effect));
    }

    bool removeEffect(AttributesComponent& a, std::string_view name) { return std::erase_if(a.run.effects, [&](const auto& e) { return e.name == name; }) > 0; }

    const AttributesComponent::Effect* findEffect(const AttributesComponent& a, std::string_view name)
    {
        for (const auto& e : a.run.effects) if (e.name == name) return &e;
        return nullptr;
    }

    void updateAttributes(Scene& scene, f32 dt, std::vector<AttributeEvent>& out)
    {
        scene.registry().each<AttributesComponent>([&](EntityId entity, AttributesComponent& a) {
            if (const std::string problem = readAttributes(a); !problem.empty()) ACH_LOG_WARN("Attributes", "{}: {}", scene.name(entity), problem);
            if (scene.localPlayer() > 0 && scene.registry().has<NetworkComponent>(entity)) return;  // T25.8: the server says how much
            for (auto& x : a.run.attributes)
            {
                const f32 rest = (std::max)(0.0f, dt - x.rest);  // of this frame, once it has rested
                x.rest = (std::max)(0.0f, x.rest - dt);
                f32 change = x.perSecond * rest;
                for (const auto& e : a.run.effects) if (e.attribute == x.name) change += e.perSecond * (e.seconds < 0.0f ? dt : (std::min)(dt, e.seconds));
                if (change != 0.0f) x.value = std::clamp(x.value + change, 0.0f, x.most);
                // Told once, however it got there.
                if (x.value <= 0.0f && !x.empty) out.push_back({ entity, false, x.name });
                x.empty = x.value <= 0.0f;
            }
            for (usize i = 0; i < a.run.effects.size();)
            {
                auto& e = a.run.effects[i];
                if (e.seconds >= 0.0f && (e.seconds -= dt) <= 0.0f) { out.push_back({ entity, true, e.name }); a.run.effects.erase(a.run.effects.begin() + static_cast<std::ptrdiff_t>(i)); }
                else ++i;
            }
        });
    }

    std::string checkCombat(AssetDatabase& assets)
    {
        const auto near01 = [](f32 a, f32 b) { return std::abs(a - b) < 1e-3f; };
        std::vector<AttributeEvent> told;

        // Attributes.
        {
            Scene scene;
            const EntityId e = scene.createEntity("Fighter");
            const EntityId hand = scene.createEntity("Hand", e);
            auto& a = scene.registry().emplace<AttributesComponent>(e);
            a.list = "health 100; stamina 60 +20 after 0.5";
            if (attributesOf(scene, hand) != &a) return "a part does not find the attributes of its character";
            if (!near01(attributeValue(a, "health"), 100.0f) || !near01(attributeMost(a, "stamina"), 60.0f)) return "the list is not read";
            if (!near01(changeAttribute(a, "stamina", -40.0f), -40.0f) || !near01(changeAttribute(a, "stamina", 500.0f), 40.0f)) return "a change does not stop at the ends";
            (void)changeAttribute(a, "stamina", -40.0f);
            updateAttributes(scene, 0.4f, told);
            if (!near01(attributeValue(a, "stamina"), 20.0f)) return "stamina comes back before its rest is over";
            updateAttributes(scene, 0.6f, told);
            if (!near01(attributeValue(a, "stamina"), 30.0f)) return "stamina does not come back with 20 a second after half a second";
            addEffect(a, { "fire", "health", 2.0f, -10.0f, 0.0f, 1.0f });
            addEffect(a, { "fire", "health", 1.0f, -10.0f, 0.0f, 1.0f });
            addEffect(a, { "rage", "stamina", -1.0f, 0.0f, 10.0f, 2.0f });
            if (!near01(attributeValue(a, "stamina"), 80.0f)) return "(30 + 10) * 2 is not 80";
            for (i32 i = 0; i < 40; ++i) updateAttributes(scene, 0.05f, told);
            if (!near01(attributeValue(a, "health"), 90.0f)) return "a burn of 10 a second for one second does not take 10";
            if (told.size() != 1 || !told[0].effectEnded || told[0].name != "fire") return "the end of an effect is not told once";
            told.clear();
            (void)changeAttribute(a, "health", -500.0f);
            updateAttributes(scene, 0.01f, told);
            updateAttributes(scene, 0.01f, told);
            if (told.size() != 1 || told[0].effectEnded || told[0].name != "health" || told[0].entity != e) return "an empty attribute is not told once";
            a.list = "health 100; oops";
            if (readAttributes(a).empty()) return "a broken list is not noticed";
        }

        // Windows and layers.
        AnimClipAsset clip{};
        clip.duration = 1.0f;
        clip.looping  = false;
        clip.events = { { 0.0f, "begin", 1.0f }, { 0.4f, "hit_start", 1.0f }, { 0.5f, "hit_end", 1.0f } };
        if (windowOpen(clip, "hit", 0.2f, 0.39f) || !windowOpen(clip, "hit", 0.39f, 0.41f) || !windowOpen(clip, "hit", 0.3f, 0.9f) || windowOpen(clip, "hit", 0.5f, 0.6f) || windowOpen(clip, "kick", 0.3f, 0.9f)) return "attack windows";
        {
            constexpr const char* kPath = "builtin://anim/selftest_layer";
            const u64 id = assets.animClip(AssetDatabase::idFromPath(kPath)) ? AssetDatabase::idFromPath(kPath) : assets.addAnimClip(kPath, clip);
            SkinnedMeshComponent s;
            AnimLayer l;
            l.clip = id; l.slot = AnimLayer::Action; l.id = 1; l.fadeIn = 0.1f; l.fadeOut = 0.2f;
            s.layers.push_back(l);
            i32 begun = 0, hits = 0;
            f32 highest = 0.0f;
            for (i32 i = 0; i < 90 && !s.layers.empty(); ++i)
            {
                advanceLayers(s, assets, 1.0f / 60.0f);
                if (s.layers.empty()) break;
                highest = (std::max)(highest, s.layers[0].weight);
                begun += layerCrossed(s.layers[0], clip, 0.0f);
                hits  += layerCrossed(s.layers[0], clip, 0.4f);
            }
            if (begun != 1 || hits != 1) return "events of an action do not come exactly once";
            if (!near01(highest, 1.0f) || !s.layers.empty()) return "an action does not fade in, end and go";
        }

        // Hits: a fast rod against a character, in one step from one side of it to the other.
        {
            Scene scene;
            const EntityId me = scene.createEntity("Attacker"), other = scene.createEntity("Target");
            scene.registry().emplace<CharacterControllerComponent>(me);
            scene.registry().emplace<CharacterControllerComponent>(other);
            scene.transform(other).position = { 0.0, 0.0, 1.5 };
            const EntityId rod = scene.createEntity("Rod", me);
            auto& v = scene.registry().emplace<HitVolumeComponent>(rod);
            v.from = {}; v.to = { 0.0f, 0.0f, 1.5f }; v.radius = 0.05f; v.always = true;
            std::vector<HitEvent> hits;
            const auto put = [&](f64 x) { scene.transform(rod).position = { x, 1.0, 0.4 }; scene.updateTransforms(); updateHits(scene, assets, hits); };
            put(-2.0);
            if (!hits.empty()) return "a rod beside a character hits it";
            put(2.0);
            if (hits.size() != 1 || hits[0].target != other || hits[0].volume != rod) return "a rod that jumps across a character does not hit it once";
            if (hits[0].direction.x < 0.9f || std::abs(hits[0].point.x) > 1.0 || std::abs(hits[0].point.z - 1.5) > 1.0) return "the place or direction of a hit is wrong";
            put(-2.0);
            if (hits.size() != 1) return "one swing hits the same character twice";
        }
        // What it costs: 100 characters, each with a weapon that is swinging.
        {
            Scene scene;
            for (i32 i = 0; i < 100; ++i)
            {
                const EntityId e = scene.createEntity("Fighter");
                scene.registry().emplace<CharacterControllerComponent>(e);
                scene.registry().emplace<AttributesComponent>(e).list = "health 100; stamina 60 +20 after 0.5";
                scene.transform(e).position = { (i % 10) * 1.5, 0.0, (i / 10) * 1.5 };
                const EntityId w = scene.createEntity("Weapon", e);
                auto& v = scene.registry().emplace<HitVolumeComponent>(w);
                v.to = { 0.0f, 1.3f, 0.0f }; v.always = true;
            }
            std::vector<HitEvent> hits;
            f64 hitMs = 0.0, attributeMs = 0.0;
            for (i32 f = 0; f < 60; ++f)
            {
                scene.registry().each<HitVolumeComponent>([&](EntityId e, HitVolumeComponent&) { scene.transform(e).position = { std::sin(f * 0.3) * 1.2, 0.3, 0.0 }; });
                scene.updateTransforms();
                const auto t0 = std::chrono::steady_clock::now();
                updateHits(scene, assets, hits);
                const auto t1 = std::chrono::steady_clock::now();
                updateAttributes(scene, 1.0f / 60.0f, told);
                attributeMs += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t1).count();
                hitMs += std::chrono::duration<f64, std::milli>(t1 - t0).count();
            }
            ACH_LOG_INFO("Combat", "100 swinging weapons among 100 characters: {:.3f} ms a frame, their attributes {:.4f} ms, {} hits", hitMs / 60.0, attributeMs / 60.0, hits.size());
            if (hits.size() < 100) return "weapons in a crowd do not hit their neighbours";
        }
        return {};
    }
}
