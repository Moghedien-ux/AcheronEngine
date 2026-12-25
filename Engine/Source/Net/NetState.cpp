#include "NetState.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace acheron::net
{
    using namespace world;
    using reflect::FieldInfo;
    using reflect::FieldType;
    using reflect::TypeInfo;
    using ecs::EntityId;

    const std::vector<const TypeInfo*>& sharedTypes()
    {
        // Not sent: what only the server needs to know (minds, paths, hits), what belongs to a screen (cameras), the ground, and the
        // transform, which has a way of its own.
        static constexpr std::string_view kNot[] = {
            "AudioListener", "BiomeClearing", "BiomeSpecies", "GroundTextures", "Block", "BlockOpening", "Camera", "CameraRig", "CameraShake", "EditorState", "Foliage", "FollowCamera", "Grass", "Hero", "HitVolume", "Lake",
            "LargeTerrain", "LevelPart", "Mind", "NavAgent", "NavArea", "NavLink", "Noticeable", "Ocean", "Prefab", "River", "Road", "Script", "Senses", "Spline", "SplineFollower", "SplineMesh", "SplinePoint",
            "StreamingSource", "Terrain", "Transform", "WorldCells", "WorldPartitionTag" };
        static const std::vector<const TypeInfo*> all = [] {
            std::vector<const TypeInfo*> out;
            for (const TypeInfo* t : reflect::TypeRegistry::instance().components()) if (std::find(std::begin(kNot), std::end(kNot), t->name) == std::end(kNot)) out.push_back(t);
            std::sort(out.begin(), out.end(), [](const TypeInfo* a, const TypeInfo* b) { return a->name < b->name; });
            return out;
        }();
        return all;
    }

    u64 typesHash()
    {
        static const u64 hash = [] {
            u64 h = 14695981039346656037ull;
            const auto mix = [&](std::string_view s) { for (const char c : s) h = (h ^ static_cast<u8>(c)) * 1099511628211ull; h = (h ^ 0xFFu) * 1099511628211ull; };
            for (const TypeInfo* t : sharedTypes())
            {
                mix(t->name);
                for (const FieldInfo& f : t->fields) { mix(f.name); h = (h ^ static_cast<u64>(f.type)) * 1099511628211ull; }
            }
            return h;
        }();
        return hash;
    }

    // ---- values ---------------------------------------------------------------------------------------------------------
    void writeValue(BitWriter& w, const FieldInfo& f, const void* value)
    {
        if (f.isArray)
        {
            const FieldInfo e = reflect::elementOf(f);
            const usize n = reflect::arraySize(f, value);
            w.number(n);
            for (usize i = 0; i < n; ++i) writeValue(w, e, reflect::arrayAt(f, const_cast<void*>(value), i));
            return;
        }
        switch (f.type)
        {
        case FieldType::Bool:     w.flag(*static_cast<const u8*>(value) != 0); break;
        case FieldType::Int:
        case FieldType::Enum:     w.whole(*static_cast<const i32*>(value)); break;
        case FieldType::UInt:     w.number(*static_cast<const u32*>(value)); break;
        case FieldType::Float:    w.real(*static_cast<const f32*>(value)); break;
        case FieldType::Vec3:
        case FieldType::Color:    w.vec(*static_cast<const Vec3*>(value)); break;
        case FieldType::Rotation: { const Quat& q = *static_cast<const Quat*>(value); w.real(q.x); w.real(q.y); w.real(q.z); w.real(q.w); break; }
        case FieldType::String:   w.text(*static_cast<const std::string*>(value)); break;
        case FieldType::Asset:    w.bits(static_cast<const reflect::AssetRef*>(value)->id, 64); break;
        case FieldType::Entity:   w.bits(static_cast<const reflect::EntityRef*>(value)->uuid, 64); break;
        case FieldType::DVec3:    { const DVec3& v = *static_cast<const DVec3*>(value); w.real64(v.x); w.real64(v.y); w.real64(v.z); break; }
        }
    }

    void readValue(BitReader& r, const FieldInfo& f, void* value)
    {
        if (f.isArray)
        {
            const FieldInfo e = reflect::elementOf(f);
            const u64 n = r.number();
            if (!r.ok() || n > r.left()) { r.fail(); return; }  // each takes a bit at least
            reflect::arrayResize(f, value, static_cast<usize>(n));
            for (usize i = 0; i < n && r.ok(); ++i) readValue(r, e, reflect::arrayAt(f, value, i));
            return;
        }
        switch (f.type)
        {
        case FieldType::Bool:     *static_cast<u8*>(value) = r.flag() ? 1 : 0; break;
        case FieldType::Int:      *static_cast<i32*>(value) = static_cast<i32>(r.whole()); break;
        case FieldType::Enum:
        {
            const i64 v = r.whole();
            if (!f.enumNames.empty() && (v < 0 || v >= static_cast<i64>(f.enumNames.size()))) { r.fail(); return; }
            *static_cast<i32*>(value) = static_cast<i32>(v);
            break;
        }
        case FieldType::UInt:     *static_cast<u32*>(value) = static_cast<u32>(r.number()); break;
        case FieldType::Float:    *static_cast<f32*>(value) = r.real(); break;
        case FieldType::Vec3:
        case FieldType::Color:    *static_cast<Vec3*>(value) = r.vec(); break;
        case FieldType::Rotation: { Quat q; q.x = r.real(); q.y = r.real(); q.z = r.real(); q.w = r.real(); if (r.ok()) *static_cast<Quat*>(value) = q; break; }
        case FieldType::String:   *static_cast<std::string*>(value) = r.text(4u << 20); break;
        case FieldType::Asset:    static_cast<reflect::AssetRef*>(value)->id = r.bits(64); break;
        case FieldType::Entity:   static_cast<reflect::EntityRef*>(value)->uuid = r.bits(64); break;
        case FieldType::DVec3:    { DVec3 v; v.x = r.real64(); v.y = r.real64(); v.z = r.real64(); if (r.ok()) *static_cast<DVec3*>(value) = v; break; }
        }
    }

    // ---- where something is ----------------------------------------------------------------------------------------------
    namespace
    {
        constexpr f64 kSteps = 512.0;   // per metre
        constexpr f32 kFastest = 128.0f;  // m/s; faster things are sent as fast as this, their places are right
        i64 steps(f64 v) { return static_cast<i64>(std::llround(v * kSteps)); }
    }

    bool Pose::same(const Pose& o) const noexcept
    {
        const Vec3 d = velocity - o.velocity;
        return steps(position.x) == steps(o.position.x) && steps(position.y) == steps(o.position.y) && steps(position.z) == steps(o.position.z)
            && std::abs(rotation.x * o.rotation.x + rotation.y * o.rotation.y + rotation.z * o.rotation.z + rotation.w * o.rotation.w) > 0.9999995f
            && d.lengthSq() < 0.02f * 0.02f && flags == o.flags && std::abs(std::remainder(yaw - o.yaw, kTwoPi)) < 0.002f;
    }

    Pose poseOf(Scene& scene, EntityId e)
    {
        Pose p;
        const TransformComponent& t = scene.transform(e);
        p.position = t.position;
        p.rotation = t.rotation;
        if (const auto* cc = scene.registry().tryGet<CharacterControllerComponent>(e))
        {
            p.velocity = cc->velocity;
            if (cc->grounded) p.velocity.y = 0.0f;
            p.yaw   = cc->yaw;
            p.flags = (cc->grounded ? Pose::Grounded : 0u) | (cc->swimming ? Pose::Swimming : 0u) | (cc->seated ? Pose::Seated : 0u) | (cc->down > 0.0f ? Pose::Down : 0u) | (cc->rooted ? Pose::Rooted : 0u);
        }
        else if (const auto* rb = scene.registry().tryGet<RigidBodyComponent>(e); rb && !rb->sleeping) p.velocity = rb->linearVelocity;
        return p;
    }

    void place(Scene& scene, EntityId e, const Pose& p)
    {
        TransformComponent& t = scene.transform(e);
        t.position = p.position;
        t.rotation = p.rotation;
        if (auto* cc = scene.registry().tryGet<CharacterControllerComponent>(e))
        {
            cc->velocity = p.velocity;
            cc->yaw      = p.yaw;
            cc->grounded = (p.flags & Pose::Grounded) != 0;
            cc->swimming = (p.flags & Pose::Swimming) != 0;
            cc->seated   = (p.flags & Pose::Seated) != 0;
            cc->rooted   = (p.flags & Pose::Rooted) != 0;
            if (cc->hold > 0.0f) cc->hold = 0.0f;
        }
        else if (auto* rb = scene.registry().tryGet<RigidBodyComponent>(e)) rb->linearVelocity = p.velocity;
    }

    void writePose(BitWriter& w, const Pose& p, const DVec3& near_, bool moves)
    {
        const i64 d[3]{ steps(p.position.x) - steps(near_.x), steps(p.position.y) - steps(near_.y), steps(p.position.z) - steps(near_.z) };
        const bool close = std::all_of(d, d + 3, [](i64 v) { return v >= -(1 << 17) && v < (1 << 17); });  // 256 m
        w.flag(close);
        for (const i64 v : d) { if (close) w.bits(static_cast<u64>(v + (1 << 17)), 18); else w.whole(v); }
        w.turn(p.rotation);
        w.flag(moves);
        if (!moves) return;
        const bool still = p.velocity.lengthSq() < 0.02f * 0.02f;
        w.flag(still);
        if (!still) for (const f32 v : { p.velocity.x, p.velocity.y, p.velocity.z }) w.part(v, kFastest, 14);
        w.part(std::remainder(p.yaw, kTwoPi), kPi, 11);
        w.bits(p.flags, 5);
    }

    Pose readPose(BitReader& r, const DVec3& near_, bool& moves)
    {
        Pose p;
        i64 d[3]{};
        const bool close = r.flag();
        for (i64& v : d) v = close ? static_cast<i64>(r.bits(18)) - (1 << 17) : std::clamp<i64>(r.whole(), -(i64{ 1 } << 50), i64{ 1 } << 50);
        p.position = { static_cast<f64>(steps(near_.x) + d[0]) / kSteps, static_cast<f64>(steps(near_.y) + d[1]) / kSteps, static_cast<f64>(steps(near_.z) + d[2]) / kSteps };
        p.rotation = r.turn();
        moves = r.flag();
        if (!moves) return p;
        if (!r.flag()) { p.velocity.x = r.part(kFastest, 14); p.velocity.y = r.part(kFastest, 14); p.velocity.z = r.part(kFastest, 14); }
        p.yaw   = r.part(kPi, 11);
        p.flags = static_cast<u32>(r.bits(5));
        return p;
    }

    Pose between(const Pose& a, const Pose& b, f32 t)
    {
        Pose p = t < 0.5f ? a : b;
        p.position = a.position + (b.position - a.position) * static_cast<f64>(t);
        p.rotation = Quat::slerp(a.rotation, b.rotation, t);
        p.velocity = a.velocity + (b.velocity - a.velocity) * t;
        p.yaw      = a.yaw + std::remainder(b.yaw - a.yaw, kTwoPi) * t;
        return p;
    }

    // ---- extras ----------------------------------------------------------------------------------------------------------
    // The time comes last in each layer: when an animation goes on as it should, that is the only thing that differs.
    namespace
    {

        u32 startOf(const AnimLayer& l, f64 now) { return static_cast<u32>(static_cast<i64>((now - l.time / (std::max)(l.rate, 0.01f)) * 1000.0)); }
    }

    bool writeExtra(u32 kind, Scene& scene, EntityId e, f64 now, BitWriter& w)
    {
        ecs::Registry& reg = scene.registry();
        if (kind == 0)
        {
            const auto* a = reg.tryGet<AttributesComponent>(e);
            if (!a || a->run.parsed.empty()) return false;
            w.number(a->run.attributes.size());
            for (const auto& x : a->run.attributes) { w.real(x.value); w.flag(x.empty); }
            return true;
        }
        if (kind == 1)
        {
            const auto* s = reg.tryGet<SkinnedMeshComponent>(e);
            if (!s) return false;
            const usize n = static_cast<usize>(std::count_if(s->layers.begin(), s->layers.end(), [](const AnimLayer& l) { return !l.leaving; }));
            w.number(n);
            for (const AnimLayer& l : s->layers)
            {
                if (l.leaving) continue;
                w.bits(0, static_cast<u32>((8 - w.bitCount() % 8) % 8));
                w.bits(startOf(l, now), 32);  // whole bytes at a known place: see sameExtra()
                w.bits(l.clip, 64);
                w.bits(l.slot, 4);
                w.whole(l.bone);
                w.real(l.rate); w.real(l.targetWeight); w.real(l.fadeIn); w.real(l.fadeOut);
                w.flag(l.stays);
                w.flag(l.blendMode != 0);
                if (l.blendMode) { w.bits(l.referenceClip, 64); w.real(l.referenceTime); w.flag(l.referenceFromRest); }
                w.text(l.maskName);
            }
            w.bits(0, static_cast<u32>((8 - w.bitCount() % 8) % 8));
            const anim::AnimGraphPlayer* g = reg.has<HeroComponent>(characterOf(scene, e)) ? nullptr : anim::inspectEntityAnimGraph(*s);  // a hero's follows from how it moves
            w.number(g ? g->params.size() : 0);
            if (g) for (const f32 v : g->params) w.real(v);
            return true;
        }
        const auto* s = reg.tryGet<SpriteComponent>(e);
        if (!s || !s->once) return false;
        w.text(s->animation);
        return true;
    }

    bool sameExtra(u32 kind, const std::vector<u8>& a, const std::vector<u8>& b)
    {
        if (a.size() != b.size()) return false;
        if (a == b) return true;
        if (kind != 1) return false;
        // The same but for the times at which the layers started, and those only a little.
        BitReader x(a), y(b);
        const u64 n = x.number();
        if (y.number() != n) return false;
        const auto even = [](BitReader& r) { if (const usize odd = r.left() % 8) (void)r.bits(static_cast<u32>(odd)); };
        for (u64 i = 0; i < n && x.ok() && y.ok(); ++i)
        {
            even(x); even(y);
            const i32 apart = static_cast<i32>(static_cast<u32>(x.bits(32)) - static_cast<u32>(y.bits(32)));
            if (std::abs(apart) > 60) return false;
            const auto rest = [](BitReader& r) {
                std::vector<u64> v{ r.bits(64), r.bits(4), static_cast<u64>(r.whole()), r.bits(32), r.bits(32), r.bits(32), r.bits(32), r.bits(1), r.bits(1) };
                if (v.back()) { v.push_back(r.bits(64)); v.push_back(r.bits(33)); }
                for (const char c : r.text()) v.push_back(static_cast<u8>(c));
                return v;
            };
            if (rest(x) != rest(y)) return false;
        }
        even(x); even(y);
        const u64 params = x.number();
        if (y.number() != params) return false;
        for (u64 i = 0; i < params && x.ok(); ++i) if (std::abs(x.real() - y.real()) > 1e-3f) return false;
        return x.ok() && y.ok();
    }

    void readExtra(u32 kind, Scene& scene, content::AssetDatabase& assets, EntityId e, f64 now, BitReader& r)
    {
        ecs::Registry& reg = scene.registry();
        const auto even = [&] { if (const usize odd = r.left() % 8) (void)r.bits(static_cast<u32>(odd)); };
        if (kind == 0)
        {
            auto* a = scene.isValid(e) ? reg.tryGet<AttributesComponent>(e) : nullptr;
            if (a) (void)readAttributes(*a);
            const u64 n = r.number();
            for (u64 i = 0; i < n && r.ok(); ++i)
            {
                const f32 value = r.real();
                const bool empty = r.flag();
                if (a && r.ok() && i < a->run.attributes.size()) { a->run.attributes[i].value = value; a->run.attributes[i].empty = empty; }
            }
            return;
        }
        if (kind == 1)
        {
            auto* s = scene.isValid(e) ? reg.tryGet<SkinnedMeshComponent>(e) : nullptr;
            const u64 n = r.number();
            std::vector<AnimLayer> wanted;
            for (u64 i = 0; i < n && r.ok(); ++i)
            {
                even();
                AnimLayer l;
                const u32 start = static_cast<u32>(r.bits(32));
                l.clip = r.bits(64);
                l.slot = static_cast<u32>(r.bits(4));
                l.bone = static_cast<i32>(r.whole());
                l.rate = std::clamp(r.real(), 0.0f, 100.0f); l.targetWeight = r.real(); l.fadeIn = (std::max)(r.real(), 1e-3f); l.fadeOut = (std::max)(r.real(), 1e-3f);
                l.stays = r.flag();
                l.blendMode = r.flag() ? 1 : 0;
                if (l.blendMode) { l.referenceClip = r.bits(64); l.referenceTime = r.real(); l.referenceFromRest = r.flag(); }
                l.maskName = r.text(256);
                l.id   = 0x80000000u | start;
                l.time = static_cast<f32>(static_cast<i32>(static_cast<u32>(static_cast<i64>(now * 1000.0)) - start)) * 0.001f * (std::max)(l.rate, 0.01f);
                if (r.ok()) wanted.push_back(std::move(l));
            }
            even();
            const u64 params = r.number();
            std::vector<f32> values;
            for (u64 i = 0; i < params && r.ok(); ++i) values.push_back(r.real());
            if (!s || !r.ok()) return;
            const content::SkeletonAsset* skel = assets.skeleton(s->skeleton.id);
            for (AnimLayer& have : s->layers)
            {
                if (have.leaving) continue;
                const auto same = std::find_if(wanted.begin(), wanted.end(), [&](const AnimLayer& l) { return l.clip == have.clip && l.slot == have.slot && l.bone == have.bone && l.maskName == have.maskName && std::abs(l.time - have.time) < 0.35f; });
                if (same == wanted.end()) { have.leaving = true; continue; }
                if (std::abs(same->time - have.time) > 0.08f) have.before = have.time = same->time;
                have.rate = same->rate; have.targetWeight = same->targetWeight; have.stays = same->stays; have.fadeOut = same->fadeOut;
                wanted.erase(same);
            }
            for (AnimLayer& l : wanted)
            {
                if (skel && l.bone >= static_cast<i32>(skel->bones.size())) continue;
                if (!assets.animClip(l.clip) && !loadBuiltinCreature(assets, l.clip)) continue;
                const content::AnimClipAsset* clip = assets.animClip(l.clip);
                if (clip && !l.stays && l.time > clip->duration) continue;  // it is over
                l.time   = (std::max)(l.time, 0.0f);
                l.before = l.time > 0.05f ? l.time : -1.0f;
                const auto at = l.slot == AnimLayer::Stance ? std::find_if(s->layers.begin(), s->layers.end(), [](const AnimLayer& x) { return x.slot == AnimLayer::Action; }) : s->layers.end();
                s->layers.insert(at, std::move(l));
            }
            if (values.empty()) return;
            if (const anim::AnimGraphPlayer* g = anim::inspectEntityAnimGraph(*s); g && g->params.size() == values.size())
                for (usize i = 0; i < values.size(); ++i) const_cast<anim::AnimGraphPlayer*>(g)->setParam(static_cast<u32>(i), values[i]);
            return;
        }
        auto* s = scene.isValid(e) ? reg.tryGet<SpriteComponent>(e) : nullptr;
        const std::string animation = r.text(256);
        if (s && r.ok()) { s->animation = animation; s->once = true; s->finished = false; s->time = 0.0f; }
    }

    // ---- walking ---------------------------------------------------------------------------------------------------------
    Walk walkOf(Scene& scene, EntityId e)
    {
        Walk w;
        const TransformComponent& t = scene.transform(e);
        const auto& c = scene.registry().get<CharacterControllerComponent>(e);
        w.position = t.position; w.rotation = t.rotation;
        w.velocity = c.velocity; w.dash = c.dash;
        w.yaw = c.yaw; w.faceYaw = c.faceYaw; w.dashSeconds = c.dashSeconds; w.dashLeft = (std::max)(c.dashLeft, 0.0f);
        w.coyote = c.coyoteTimer; w.through = c.through; w.hold = (std::max)(c.hold, 0.0f); w.down = (std::max)(c.down, 0.0f);
        w.grounded = c.grounded; w.facing = c.facing; w.rooted = c.rooted; w.seated = c.seated; w.swimming = c.swimming;
        if (scene.isValid(c.ground)) { w.ground = scene.uuid(c.ground); w.groundOffset = c.groundOffset; }
        return w;
    }

    void setWalk(Scene& scene, EntityId e, const Walk& w)
    {
        TransformComponent& t = scene.transform(e);
        auto& c = scene.registry().get<CharacterControllerComponent>(e);
        t.position = w.position; t.rotation = w.rotation;
        c.velocity = w.velocity; c.dash = w.dash;
        c.yaw = w.yaw; c.faceYaw = w.faceYaw; c.dashSeconds = w.dashSeconds; c.dashLeft = w.dashLeft;
        c.coyoteTimer = w.coyote; c.through = w.through; c.hold = w.hold; c.down = w.down;
        c.grounded = w.grounded; c.facing = w.facing; c.rooted = w.rooted; c.seated = w.seated; c.swimming = w.swimming;
        c.ground = w.ground ? scene.findByUuid(w.ground) : ecs::kNullEntity;
        c.groundOffset = w.groundOffset;
        if (scene.isValid(c.ground) && scene.registry().has<TransformComponent>(c.ground)) c.groundRotation = scene.transform(c.ground).rotation;
    }

    void writeWalk(BitWriter& w, const Walk& s)
    {
        w.real64(s.position.x); w.real64(s.position.y); w.real64(s.position.z);
        w.real(s.rotation.x); w.real(s.rotation.y); w.real(s.rotation.z); w.real(s.rotation.w);
        w.vec(s.velocity);
        w.real(s.yaw);
        for (const bool b : { s.grounded, s.facing, s.rooted, s.seated, s.swimming, s.dashLeft > 0.0f, s.ground != 0 }) w.flag(b);
        if (s.facing) w.real(s.faceYaw);
        if (s.dashLeft > 0.0f) { w.vec(s.dash); w.real(s.dashSeconds); w.real(s.dashLeft); }
        if (s.ground) { w.bits(s.ground, 64); w.vec(s.groundOffset); }
        for (const f32 v : { s.coyote, s.through, s.hold, s.down }) { w.flag(v != 0.0f); if (v != 0.0f) w.real(v); }
    }

    Walk readWalk(BitReader& r)
    {
        Walk s;
        s.position.x = r.real64(); s.position.y = r.real64(); s.position.z = r.real64();
        s.rotation.x = r.real(); s.rotation.y = r.real(); s.rotation.z = r.real(); s.rotation.w = r.real();
        s.velocity = r.vec();
        s.yaw = r.real();
        s.grounded = r.flag(); s.facing = r.flag(); s.rooted = r.flag(); s.seated = r.flag(); s.swimming = r.flag();
        const bool dashes = r.flag(), stands = r.flag();
        if (s.facing) s.faceYaw = r.real();
        if (dashes) { s.dash = r.vec(); s.dashSeconds = r.real(); s.dashLeft = r.real(); }
        if (stands) { s.ground = r.bits(64); s.groundOffset = r.vec(); }
        for (f32* v : { &s.coyote, &s.through, &s.hold, &s.down }) if (r.flag()) *v = r.real();
        return s;
    }
}
