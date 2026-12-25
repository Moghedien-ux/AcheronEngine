// What holds the pieces of a breakable thing together while it is played (T25.9). Between two pieces that touch there is a bond; blows take
// from it, and what hangs on nothing any more leaves as one body. Cutting is in Fracture.cpp.
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/CollisionShapes.h>
#include <Acheron/World/Breaking.h>
#include <Acheron/World/Combat.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::world
{
    namespace
    {
        f64 msSince(std::chrono::steady_clock::time_point t) { return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t).count(); }

        // Where it is now; TransformComponent::world is from the last frame.
        void placeNow(const Scene& scene, EntityId e, DVec3& position, Quat& rotation, Vec3& scale)
        {
            const TransformComponent& t = scene.registry().get<TransformComponent>(e);
            position = t.position;
            rotation = t.rotation;
            scale    = t.scale;
            for (EntityId p = scene.parentOf(e); scene.isValid(p); p = scene.parentOf(p))
            {
                const TransformComponent& q = scene.registry().get<TransformComponent>(p);
                position = q.position + DVec3(q.rotation.rotate(position.toFloat() * q.scale));
                rotation = q.rotation * rotation;
                scale    = scale * q.scale;
            }
        }

        const BreakableComponent* breakableAt(const Scene& scene, EntityId e) { return scene.isValid(e) ? scene.registry().tryGet<BreakableComponent>(e) : nullptr; }

        f32 outside(const AABB& box, const Vec3& p)  // how far a point is from a box
        {
            const Vec3 d = Vec3::max(Vec3::max(box.min - p, p - box.max), Vec3{ 0, 0, 0 });
            return d.length();
        }

        const RigidBodyComponent* movingBody(const Scene& scene, EntityId e, EntityId* which = nullptr)
        {
            for (; scene.isValid(e); e = scene.parentOf(e))
                if (const auto* rb = scene.registry().tryGet<RigidBodyComponent>(e)) { if (which) *which = e; return rb->bodyType == RigidBodyType::Dynamic ? rb : nullptr; }
            return nullptr;
        }
    }

    EntityId breakableOf(const Scene& scene, EntityId e)
    {
        for (; scene.isValid(e); e = scene.parentOf(e))
        {
            if (const auto* p = scene.registry().tryGet<PieceComponent>(e)) return scene.isValid(p->root) ? p->root : ecs::kNullEntity;
            if (scene.registry().has<BreakableComponent>(e)) return e;
            if (scene.registry().has<RigidBodyComponent>(e)) break;
        }
        return ecs::kNullEntity;
    }

    f32 brokenShare(const Scene& scene, EntityId breakable)
    {
        const BreakableComponent* b = breakableAt(scene, breakable);
        if (!b || b->groups.empty()) return 0.0f;
        return static_cast<f32>(std::ranges::count_if(b->groups, [](i32 g) { return g != 0; })) / static_cast<f32>(b->groups.size());
    }

    u32 breakAt(Scene& scene, const BreakBlow& blow, EntityId only)
    {
        if (scene.localPlayer() > 0 || blow.damage <= 0.0f) return 0;  // T25.8: the server says what breaks
        const BreakableComponent::Blow what{ blow.at, blow.damage, blow.radius, blow.push, blow.burst };
        if (only)
        {
            const EntityId e = breakableOf(scene, only);
            if (!scene.isValid(e)) return 0;
            scene.registry().get<BreakableComponent>(e).blows.push_back(what);
            return 1;
        }
        u32 count = 0;
        scene.registry().each<BreakableComponent, TransformComponent>([&](EntityId e, BreakableComponent& b, const TransformComponent&) {
            const auto* mr = scene.registry().tryGet<MeshRendererComponent>(e);
            const content::MeshAsset* mesh = mr ? scene.mesh(mr->mesh.id) : nullptr;
            if (!mesh) return;
            if (!b.opened)
            {
                DVec3 p{}; Quat q{}; Vec3 s{};
                placeNow(scene, e, p, q, s);
                const Vec3 at = q.conjugate().rotate((blow.at - p).toFloat());
                AABB box;
                box.expand(mesh->bounds.min * s);
                box.expand(mesh->bounds.max * s);
                if (outside(box, at) > (blow.radius > 0.0f ? blow.radius : 0.25f)) return;
            }
            b.blows.push_back(what);
            ++count;
        });
        return count;
    }

    // =================================================================================
    // Cutting in the background
    // =================================================================================
    std::vector<u64> Breakables::s_free;
    u32 Breakables::s_made = 0;

    Breakables::~Breakables()
    {
        for (auto& [k, s] : m_sets)
        {
            if (s->cutting.valid()) s->cutting.wait();
            for (const u64 id : s->skin) if (id) s_free.push_back(id);
            for (const u64 id : s->inside) if (id) s_free.push_back(id);
        }
    }

    void Breakables::reset()
    {
        m_things.clear();
        m_loose.clear();
        m_events.clear();
    }

    std::shared_ptr<Breakables::Set> Breakables::setOf(const Scene& scene, content::AssetDatabase& assets, JobSystem& jobs, EntityId e, const BreakableComponent& b)
    {
        const auto* mr = scene.registry().tryGet<MeshRendererComponent>(e);
        const content::MeshAsset* mesh = mr ? assets.mesh(mr->mesh.id) : nullptr;
        if (!mesh || mesh->skinned || mesh->cpuIndices.empty() || mesh->cpuVertices.empty()) return nullptr;
        DVec3 p{}; Quat q{}; Vec3 scale{};
        placeNow(scene, e, p, q, scale);
        FractureSettings how;
        how.pattern = b.pattern;
        how.pieces  = static_cast<u32>(std::clamp(b.pieces, 2, 512));
        how.seed    = static_cast<u32>(b.seed);
        how.rough   = std::clamp(b.rough, 0.0f, 1.0f);
        how.tile    = b.tile;
        how.apart   = b.inside.isValid();
        for (i32 i = 0; i < 3; ++i) how.scale[i] = std::round(scale[i] * 8192.0f) / 8192.0f;

        u64 key = content::hashBytes(&mesh->id, sizeof(mesh->id));
        const auto mix = [&](const auto& v) { key = content::hashBytes(&v, sizeof(v), key); };
        mix(mesh->revision); mix(how.pattern); mix(how.pieces); mix(how.seed); mix(how.rough); mix(how.tile); mix(how.apart); mix(how.scale);
        std::shared_ptr<Set>& set = m_sets[key];
        if (!set)
        {
            set = std::make_shared<Set>();
            set->key = key;
            std::vector<content::Vertex> vertices = mesh->cpuVertices;
            // Of a heavy mesh a coarser level: the pieces are small and many.
            const content::MeshLod* level = nullptr;
            constexpr u32 kMost = 20000 * 3;
            if (mesh->cpuIndices.size() > kMost) for (usize l = 1; l < mesh->lods.size(); ++l) { level = &mesh->lods[l]; if (level->indexCount <= kMost) break; }
            std::vector<u32> indices;
            const usize first = level ? level->firstIndex - mesh->firstIndex : 0;
            if (level && first + level->indexCount <= mesh->cpuIndices.size()) indices.assign(mesh->cpuIndices.begin() + static_cast<std::ptrdiff_t>(first), mesh->cpuIndices.begin() + static_cast<std::ptrdiff_t>(first + level->indexCount));
            else indices.assign(mesh->cpuIndices.begin(), mesh->cpuIndices.begin() + static_cast<std::ptrdiff_t>((std::min)(mesh->cpuIndices.size(), static_cast<usize>(mesh->indexCount))));
            set->cutting = jobs.enqueue([vertices = std::move(vertices), indices = std::move(indices), how] { return std::make_shared<Fracture>(fracture(vertices, indices, how)); });
        }
        set->seen = m_frame;
        return set;
    }

    void Breakables::handOver(content::AssetDatabase& assets, Set& set, f64 budgetMs)
    {
        if (set.ready) return;
        if (set.cutting.valid())
        {
            if (budgetMs > 0.0 && set.cutting.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            set.toHand = set.cutting.get();
            auto light = std::make_shared<Fracture>();  // what stays: all but the meshes
            light->bonds = set.toHand->bonds; light->bounds = set.toHand->bounds; light->volume = set.toHand->volume; light->size = set.toHand->size;
            light->lines = std::move(set.toHand->lines); light->milliseconds = set.toHand->milliseconds;
            for (const FracturePiece& p : set.toHand->pieces) { FracturePiece& n = light->pieces.emplace_back(); n.middle = p.middle; n.bounds = p.bounds; n.volume = p.volume; n.deep = p.deep; }
            set.cut = light;
            m_stats.cutMs += static_cast<f32>(light->milliseconds);
        }
        if (!set.toHand) return;
        const auto began = std::chrono::steady_clock::now();
        const auto give = [&](content::MeshData& data) -> u64 {
            if (data.indices.empty()) return 0;
            u64 id = 0;
            if (!s_free.empty()) { id = s_free.back(); s_free.pop_back(); if (!assets.updateMesh(id, std::move(data), false)) id = 0; }
            else
            {
                const u32 n = s_made++;
                id = assets.addMesh(std::format("generated://breaking/{}", n), std::format("Piece {}", n), std::move(data), false);
            }
            if (id) assets.noteSoon(id);
            return id; };
        while (set.skin.size() < set.toHand->pieces.size())
        {
            FracturePiece& p = set.toHand->pieces[set.skin.size()];
            const u64 skin = give(p.skin);
            set.skin.push_back(skin);
            set.inside.push_back(give(p.inside));
            if (const content::MeshAsset* m = assets.mesh(skin)) (void)physics::hullOf(*m);  // now, not when it breaks
            if (budgetMs > 0.0 && msSince(began) > budgetMs && set.skin.size() < set.toHand->pieces.size()) return;
        }
        set.toHand.reset();
        set.ready = true;
    }

    std::shared_ptr<const Fracture> Breakables::preview(const Scene& scene, content::AssetDatabase& assets, JobSystem& jobs, EntityId e)
    {
        const BreakableComponent* b = breakableAt(scene, e);
        const std::shared_ptr<Set> set = b ? setOf(scene, assets, jobs, e, *b) : nullptr;
        if (!set) return nullptr;
        set->seen = m_frame;
        if (!set->cut && set->cutting.valid() && set->cutting.wait_for(std::chrono::seconds(0)) == std::future_status::ready) handOver(assets, *set, 0.001);
        return set->cut;
    }

    // =================================================================================
    // Pieces
    // =================================================================================
    void Breakables::placeOf(const Scene& scene, const Thing& t, i32 group, DVec3& position, Quat& rotation, Vec3& origin) const
    {
        const auto it = t.bodies.find(group);
        const EntityId e = it != t.bodies.end() ? it->second.entity : t.root;
        origin = it != t.bodies.end() ? it->second.origin : Vec3{};
        Vec3 scale;
        placeNow(scene, e, position, rotation, scale);
    }

    // Its pieces take the place of the whole. `gone`: groups that left before it was here.
    void Breakables::open(Scene& scene, Thing& t, const std::vector<i32>& gone)
    {
        ecs::Registry& reg = scene.registry();
        const Fracture& cut = *t.set->cut;
        const MeshRendererComponent mr = reg.get<MeshRendererComponent>(t.root);
        const BreakableComponent b = reg.get<BreakableComponent>(t.root);
        const ColliderComponent* own = reg.tryGet<ColliderComponent>(t.root);
        ColliderComponent collider{};
        if (own) { collider.layer = own->layer; collider.material = own->material; }
        collider.shape = ColliderShape::Hull;
        const bool solid = own != nullptr && !own->isTrigger;
        const auto over = [](f32 v) { return std::abs(v) > 1e-6f ? 1.0f / v : 1.0f; };
        const Vec3 shrink{ over(t.scale.x), over(t.scale.y), over(t.scale.z) };
        t.pieces.assign(cut.pieces.size(), ecs::kNullEntity);
        t.groups.assign(cut.pieces.size(), 0);
        for (usize i = 0; i < cut.pieces.size(); ++i)
        {
            if (i < gone.size() && gone[i] != 0) { t.groups[i] = gone[i]; continue; }
            const FracturePiece& p = cut.pieces[i];
            const EntityId e = scene.createEntity("Piece", t.root);
            TransformComponent& tr = scene.transform(e);
            tr.position = DVec3(p.middle * shrink);
            tr.scale    = shrink;
            reg.emplace<PieceComponent>(e) = { t.root, static_cast<i32>(i) };
            MeshRendererComponent& m = reg.emplace<MeshRendererComponent>(e);
            m.mesh.id     = t.set->skin[i];
            m.material    = p.deep && b.inside.isValid() ? b.inside : mr.material;
            m.castShadows = mr.castShadows;
            m.visible     = mr.visible;
            if (solid) reg.emplace<ColliderComponent>(e) = collider;
            if (t.set->inside[i])
            {
                const EntityId in = scene.createEntity("Inside", e);
                reg.emplace<PieceComponent>(in) = { t.root, static_cast<i32>(i) };
                MeshRendererComponent& n = reg.emplace<MeshRendererComponent>(in);
                n.mesh.id     = t.set->inside[i];
                n.material    = b.inside;
                n.castShadows = mr.castShadows;
                n.visible     = mr.visible;
            }
            t.pieces[i] = e;
        }
        reg.get<BreakableComponent>(t.root).opened = true;
        reg.get<MeshRendererComponent>(t.root).shown = kNothingShown;
    }

    std::vector<i32> Breakables::connected(const Thing& t, const BreakableComponent& b) const
    {
        const Fracture& cut = *t.set->cut;
        const usize n = cut.pieces.size();
        std::vector<u32> up(n);
        for (u32 i = 0; i < n; ++i) up[i] = i;
        const auto top = [&](u32 i) { while (up[i] != i) i = up[i] = up[up[i]]; return i; };
        const auto groupOf = [&](usize i) { return t.groups.empty() ? 0 : t.groups[i]; };
        for (usize i = 0; i < cut.bonds.size(); ++i)
            if (const FractureBond& k = cut.bonds[i]; t.health[i] > 0.0f && groupOf(k.a) == groupOf(k.b)) up[top(k.a)] = top(k.b);
        std::vector<f32> volume(n, 0.0f);
        std::vector<u8> held(n, 0);
        for (u32 i = 0; i < n; ++i) { volume[top(i)] += cut.pieces[i].volume; held[top(i)] |= static_cast<u8>(t.still && groupOf(i) == 0 && holdsAt(cut, i, b.hold)); }
        // The biggest part of a group keeps its number, or what is held of the thing that stands.
        std::unordered_map<i32, u32> best;
        i32 next = 1;
        for (u32 i = 0; i < n; ++i)
        {
            const i32 g = groupOf(i);
            next = (std::max)(next, g + 1);
            if (top(i) != i) continue;
            if (g == 0 && t.still) continue;
            const auto [it, fresh] = best.emplace(g, i);
            if (!fresh && volume[i] > volume[it->second]) it->second = i;
        }
        std::vector<i32> number(n, -1), out(n);
        for (u32 i = 0; i < n; ++i)
        {
            const u32 r = top(i);
            const i32 g = groupOf(i);
            if (number[r] < 0)
            {
                const bool keeps = g == 0 && t.still ? held[r] != 0 : best[g] == r;
                number[r] = keeps ? g : next++;
            }
            out[i] = number[r];
        }
        return out;
    }

    bool Breakables::holdsAt(const Fracture& cut, usize piece, BreakHold hold)
    {
        const AABB &all = cut.bounds, &p = cut.pieces[piece].bounds;
        const Vec3 wide = all.max - all.min, off = wide * 0.01f + Vec3{ 1e-4f, 1e-4f, 1e-4f };
        const bool below = p.min.y <= all.min.y + off.y, above = p.max.y >= all.max.y - off.y;
        // The sides of a wall are the ends of its longer way.
        const i32 along = wide.x >= wide.z ? 0 : 2;
        const bool sides = p.min[along] <= all.min[along] + off[along] || p.max[along] >= all.max[along] - off[along];
        switch (hold)
        {
        case BreakHold::Below:         return below;
        case BreakHold::BelowAndSides: return below || sides;
        case BreakHold::Around:        return below || sides || above;
        case BreakHold::Above:         return above;
        }
        return below;
    }

    // Weight as a stream through the bonds down to where the thing is held: how much of the thing hangs on each square metre.
    // Solved with conjugate gradients. True: something gave way.
    bool Breakables::weigh(Thing& t, const BreakableComponent& b) const
    {
        const Fracture& cut = *t.set->cut;
        const usize n = cut.pieces.size();
        std::vector<u32> row(n, ~0u);
        std::vector<f64> weight;
        for (usize i = 0; i < n; ++i) if (t.groups[i] == 0 && !holdsAt(cut, i, b.hold)) { row[i] = static_cast<u32>(weight.size()); weight.push_back(cut.pieces[i].volume); }
        if (weight.empty()) return false;
        struct Way { u32 a, b; f64 k; usize bond; };
        std::vector<Way> ways;
        std::vector<f64> diagonal(weight.size(), 1e-9);
        for (usize i = 0; i < cut.bonds.size(); ++i)
        {
            const FractureBond& k = cut.bonds[i];
            if (t.health[i] <= 0.0f || t.groups[k.a] != 0 || t.groups[k.b] != 0 || (row[k.a] == ~0u && row[k.b] == ~0u)) continue;
            const f64 c = k.area / (std::max)((cut.pieces[k.a].middle - cut.pieces[k.b].middle).length(), 1e-4f);
            ways.push_back({ row[k.a], row[k.b], c, i });
            if (row[k.a] != ~0u) diagonal[row[k.a]] += c;
            if (row[k.b] != ~0u) diagonal[row[k.b]] += c;
        }
        const usize m = weight.size();
        std::vector<f64> x(m, 0.0), r = weight, z(m), p(m), q(m);
        f64 rz = 0.0, start = 0.0;
        for (usize i = 0; i < m; ++i) { z[i] = r[i] / diagonal[i]; p[i] = z[i]; rz += r[i] * z[i]; }
        start = rz;
        for (u32 step = 0; step < 200 && rz > start * 1e-8; ++step)
        {
            for (usize i = 0; i < m; ++i) q[i] = 1e-9 * p[i];
            for (const Way& w : ways)
            {
                const f64 d = w.k * ((w.a != ~0u ? p[w.a] : 0.0) - (w.b != ~0u ? p[w.b] : 0.0));
                if (w.a != ~0u) q[w.a] += d;
                if (w.b != ~0u) q[w.b] -= d;
            }
            f64 pq = 0.0;
            for (usize i = 0; i < m; ++i) pq += p[i] * q[i];
            if (pq <= 0.0) break;
            const f64 a = rz / pq;
            f64 next = 0.0;
            for (usize i = 0; i < m; ++i) { x[i] += a * p[i]; r[i] -= a * q[i]; z[i] = r[i] / diagonal[i]; next += r[i] * z[i]; }
            for (usize i = 0; i < m; ++i) p[i] = z[i] + p[i] * (next / rz);
            rz = next;
        }
        const auto load = [&](const Way& w) { return static_cast<f32>(std::abs(w.k * ((w.a != ~0u ? x[w.a] : 0.0) - (w.b != ~0u ? x[w.b] : 0.0))) / (std::max)(cut.bonds[w.bond].area, 1e-6f)); };
        f32 most = 0.0f;
        for (const Way& w : ways) most = (std::max)(most, load(w));
        if (most <= b.carries) return false;
        for (const Way& w : ways) if (const f32 l = load(w); l > b.carries && l > most * 0.8f) t.health[w.bond] = 0.0f;
        return true;
    }

    // What a blow does to the bonds. How far it reached, 0 = everything held.
    f32 Breakables::strike(Scene& scene, Thing& t, const BreakableComponent& b, const BreakBlow& blow)
    {
        const Fracture& cut = *t.set->cut;
        const auto groupOf = [&](usize i) { return t.groups.empty() ? 0 : t.groups[i]; };
        const f32 reach = blow.radius > 0.0f ? (std::max)(blow.radius, cut.size * 0.5f) : cut.size * 0.75f * (1.0f + std::sqrt(blow.damage / (std::max)(b.strength, 1e-3f)));

        // The place in the space of each group, and the piece that is hit first.
        std::unordered_map<i32, Vec3> places;
        const auto placeIn = [&](i32 g) {
            const auto [it, fresh] = places.try_emplace(g);
            if (fresh)
            {
                DVec3 p{}; Quat q{}; Vec3 o{};
                placeOf(scene, t, g, p, q, o);
                it->second = q.conjugate().rotate((blow.at - p).toFloat()) + o;
            }
            return it->second; };
        usize nearest = cut.pieces.size();
        f32 closest = 1e30f;
        for (usize i = 0; i < cut.pieces.size(); ++i)
        {
            const i32 g = groupOf(i);
            if (g != 0 && !t.bodies.contains(g)) continue;  // it went away
            const Vec3 at = placeIn(g);
            const f32 d = outside(cut.pieces[i].bounds, at) + (at - cut.pieces[i].middle).length() * 0.01f;
            if (d < closest) { closest = d; nearest = i; }
        }
        if (nearest == cut.pieces.size() || closest > (blow.radius > 0.0f ? blow.radius : (std::max)(reach, 0.5f))) return 0.0f;
        bool gave = false;
        for (usize i = 0; i < cut.bonds.size(); ++i)
        {
            const FractureBond& k = cut.bonds[i];
            const i32 g = groupOf(k.a);
            if (t.health[i] <= 0.0f || g != groupOf(k.b) || (blow.radius <= 0.0f && g != groupOf(nearest)) || (g != 0 && !t.bodies.contains(g))) continue;
            const f32 share = k.a == nearest || k.b == nearest ? 1.0f : std::clamp(1.0f - (k.at - placeIn(g)).length() / reach, 0.0f, 1.0f);
            t.health[i] -= blow.damage * share;
            gave |= t.health[i] <= 0.0f;
        }
        return gave ? reach : 0.0f;
    }

    u32 Breakables::regroup(Scene& scene, Thing& t, std::vector<i32> now, std::span<const Reached> blows)
    {
        ecs::Registry& reg = scene.registry();
        const Fracture& cut = *t.set->cut;
        const BreakableComponent b = reg.get<BreakableComponent>(t.root);
        std::unordered_map<i32, std::vector<u32>> members;
        u32 off = 0;
        for (u32 i = 0; i < now.size(); ++i)
        {
            if (now[i] == t.groups[i]) continue;
            members[now[i]].push_back(i);
            ++off;
        }
        if (!off) return 0;
        for (auto& [group, list] : members)
        {
            const i32 old = t.groups[list[0]];
            const bool known = old == 0 || t.bodies.contains(old);
            if (!known || group == 0) { for (const u32 i : list) t.groups[i] = now[i]; continue; }
            DVec3 at{}; Quat turn{}; Vec3 origin{};
            placeOf(scene, t, old, at, turn, origin);
            const EntityId from = old == 0 ? t.root : t.bodies.at(old).entity;
            const RigidBodyComponent* was = movingBody(scene, from);
            const Vec3 speed = was ? was->linearVelocity : Vec3{}, spin = was ? was->angularVelocity : Vec3{};
            f32 volume = 0.0f;
            Vec3 middle{};
            for (const u32 i : list) { volume += cut.pieces[i].volume; middle += cut.pieces[i].middle * cut.pieces[i].volume; }
            middle = volume > 0.0f ? middle / volume : cut.pieces[list[0]].middle;
            const DVec3 there = at + DVec3(turn.rotate(middle - origin));

            const bool single = list.size() == 1;
            const EntityId body = single ? t.pieces[list[0]] : scene.createEntity("Broken Part");
            if (!scene.isValid(body)) { t.groups[list[0]] = group; continue; }
            if (single) scene.setParent(body, ecs::kNullEntity, false);
            else reg.emplace<PieceComponent>(body) = { t.root, -1 };
            {
                TransformComponent& tr = scene.transform(body);
                tr.position = there;
                tr.rotation = turn;
                tr.scale    = { 1, 1, 1 };
            }
            for (const u32 i : list)
            {
                t.groups[i] = group;
                if (auto* piece = scene.isValid(t.pieces[i]) ? reg.tryGet<PieceComponent>(t.pieces[i]) : nullptr) piece->fresh = true;
                if (single || !scene.isValid(t.pieces[i])) continue;
                scene.setParent(t.pieces[i], body, false);
                TransformComponent& tr = scene.transform(t.pieces[i]);
                tr.position = DVec3(cut.pieces[i].middle - middle);
                tr.rotation = Quat{};
                tr.scale    = { 1, 1, 1 };
            }
            scene.updateTree(body);
            RigidBodyComponent rb;
            if (const auto* own = reg.tryGet<RigidBodyComponent>(t.root)) { rb = *own; rb.bodyType = RigidBodyType::Dynamic; rb.freezeRotation = false; rb.forceAccum = rb.torqueAccum = rb.massOffset = {}; rb.sleeping = false; rb.sleepTimer = 0.0f; }
            rb.mass = t.mass > 0.0f ? (std::max)(t.mass * volume / (std::max)(cut.volume, 1e-9f), 1e-3f) : 0.0f;
            const Reached* near_ = &blows[0];  // the one that did it is the nearest one
            for (const Reached& r : blows) if ((there - r.blow.at).toFloat().lengthSq() < (there - near_->blow.at).toFloat().lengthSq()) near_ = &r;
            const BreakBlow& blow = near_->blow;
            const f32 radius = near_->radius;
            const Vec3 away = (there - blow.at).toFloat();
            const f32 far_ = away.length();
            const f32 share = std::clamp(1.0f - far_ / (std::max)(radius * 1.6f, 1e-3f), 0.1f, 1.0f);
            Vec3 push = blow.push * share;
            if (blow.burst > 0.0f) push += (far_ > 1e-3f ? away / far_ : Vec3{ 0, 1, 0 }) * (blow.burst * share / (rb.mass > 0.0f ? rb.mass : (std::max)(volume * 1500.0f, 0.05f)));
            if (const f32 l = push.length(); l > 25.0f) push = push * (25.0f / l);
            const Vec3 arm = (there - at).toFloat();
            rb.linearVelocity  = speed + Vec3::cross(spin, arm) + push;
            const f32 wide = std::cbrt((std::max)(volume, 1e-6f));
            Vec3 roll = far_ > 1e-3f ? Vec3::cross(away / far_, push) * (0.6f / wide) : Vec3{};
            if (const f32 l = roll.length(); l > 12.0f) roll = roll * (12.0f / l);
            rb.angularVelocity = spin + roll;
            if (reg.has<RigidBodyComponent>(body)) reg.get<RigidBodyComponent>(body) = rb;
            else reg.emplace<RigidBodyComponent>(body) = rb;
            t.bodies[group] = { body, middle };
            if (b.stays > 0.0f && volume < cut.volume * 0.34f + 1e-6f) m_loose.push_back({ body, 0.0f, b.stays * (0.8f + 0.4f * static_cast<f32>(list[0] % 7) / 6.0f), 0.0f, { 1, 1, 1 }, static_cast<u32>(list.size()) });
            else m_loose.push_back({ body, 0.0f, 0.0f, 0.0f, { 1, 1, 1 }, static_cast<u32>(list.size()) });
        }
        // Bodies that nothing is left of.
        for (auto it = t.bodies.begin(); it != t.bodies.end();)
        {
            if (std::ranges::find(t.groups, it->first) != t.groups.end()) { ++it; continue; }
            if (scene.isValid(it->second.entity) && scene.childrenOf(it->second.entity).empty() && reg.get<PieceComponent>(it->second.entity).piece < 0) scene.destroyEntity(it->second.entity);
            it = t.bodies.erase(it);
        }
        // What is left of a thing that moves is lighter.
        if (auto* rb = reg.tryGet<RigidBodyComponent>(t.root); rb && t.mass > 0.0f)
        {
            f32 left = 0.0f;
            for (usize i = 0; i < t.groups.size(); ++i) if (t.groups[i] == 0) left += cut.pieces[i].volume;
            rb->mass = (std::max)(t.mass * left / (std::max)(cut.volume, 1e-9f), 1e-3f);
        }
        if (auto* rb = reg.tryGet<RigidBodyComponent>(t.root)) { rb->sleeping = false; rb->sleepTimer = 0.0f; }
        return off;
    }

    void Breakables::age(Scene& scene, f32 dt)
    {
        ecs::Registry& reg = scene.registry();
        std::erase_if(m_loose, [&](const Loose& l) { return !scene.isValid(l.body) || !reg.has<PieceComponent>(l.body); });
        u32 pieces = 0;
        for (const Loose& l : m_loose) if (l.fade <= 0.0f) pieces += l.pieces;
        for (Loose& l : m_loose)  // the oldest are at the front
        {
            const bool tooMany = pieces > mostLoose;
            if (l.age < 1.0f && l.age + dt >= 1.0f)
            {
                if (auto* p = reg.tryGet<PieceComponent>(l.body)) p->fresh = false;
                for (const EntityId c : scene.childrenOf(l.body)) if (auto* p = reg.tryGet<PieceComponent>(c)) p->fresh = false;
            }
            l.age += dt;
            if (l.fade <= 0.0f && (tooMany || (l.stays > 0.0f && l.age > l.stays)))
            {
                if (tooMany) pieces -= (std::min)(pieces, l.pieces);
                l.fade = 1e-4f;
                l.scale = scene.transform(l.body).scale;
                // Nothing touches it from now on.
                if (reg.has<RigidBodyComponent>(l.body)) reg.remove<RigidBodyComponent>(l.body);
                if (reg.has<ColliderComponent>(l.body)) reg.remove<ColliderComponent>(l.body);
                for (const EntityId c : scene.childrenOf(l.body)) if (reg.has<ColliderComponent>(c)) reg.remove<ColliderComponent>(c);
            }
            if (l.fade <= 0.0f) continue;
            l.fade += dt / 0.6f;
            scene.transform(l.body).scale = l.scale * (std::max)(1.0f - l.fade, 0.01f);
            if (l.fade >= 1.0f) { const EntityId e = l.body; l.body = ecs::kNullEntity; scene.destroyEntity(e); }
        }
        m_stats.loose  = static_cast<u32>(m_loose.size());
        m_stats.pieces = pieces;
    }

    // =================================================================================
    void Breakables::update(Scene& scene, content::AssetDatabase& assets, JobSystem& jobs, std::span<const physics::CollisionEvent> hits, f32 dt, bool playing, bool wait)
    {
        m_events.clear();
        ++m_frame;
        ecs::Registry& reg = scene.registry();
        std::vector<EntityId> all;
        if (playing) reg.each<BreakableComponent>([&](EntityId e, const BreakableComponent&) { all.push_back(e); });
        m_stats.things = static_cast<u32>(all.size());
        if (all.empty() && m_loose.empty() && m_things.empty() && m_sets.empty()) { m_stats.milliseconds = 0.0f; return; }
        const auto began = std::chrono::steady_clock::now();
        if (m_scene != &scene || !playing) { reset(); m_scene = &scene; }
        const bool follows = scene.localPlayer() > 0;  // T25.8: the server says what breaks

        // ---- what hit what ----
        struct Through { EntityId body, thing; Vec3 speed; f32 mass; u32 before; };
        std::vector<Through> through;
        if (!follows && !all.empty())
            for (const physics::CollisionEvent& h : hits)
                for (i32 side = 0; side < 2; ++side)
                {
                    const EntityId self = side ? h.entityB : h.entityA, other = side ? h.entityA : h.entityB;
                    const EntityId thing = scene.isValid(self) ? breakableOf(scene, self) : ecs::kNullEntity;
                    if (!thing || (scene.isValid(other) && breakableOf(scene, other) == thing)) continue;
                    BreakableComponent& b = reg.get<BreakableComponent>(thing);
                    if (b.fromImpact <= 0.0f) continue;
                    EntityId ownBody{ ecs::kNullEntity }, otherBody{ ecs::kNullEntity };
                    const auto* own = movingBody(scene, self, &ownBody);
                    const auto* moving = scene.isValid(other) ? movingBody(scene, other, &otherBody) : nullptr;
                    const auto* walks = scene.isValid(other) ? reg.tryGet<CharacterControllerComponent>(other) : nullptr;
                    const f32 m0 = own ? physics::SimPhysics::mass(scene, ownBody) : 0.0f, m1 = moving ? physics::SimPhysics::mass(scene, otherBody) : walks ? 75.0f : 0.0f;
                    const f32 mass = m0 > 0.0f && m1 > 0.0f ? m0 * m1 / (m0 + m1) : (std::max)(m0, m1);  // 0: it does not move
                    const f32 damage = mass * h.impactSpeed * b.fromImpact;
                    if (h.impactSpeed < 1.5f || damage < b.strength * 0.05f) continue;
                    const Vec3 way = h.normal * (side ? -h.impactSpeed : h.impactSpeed);  // of the other one, towards it. The normal looks from B to A
                    b.blows.push_back({ DVec3(h.point), damage, 0.0f, way * (m1 > 0.0f ? 0.5f : 0.15f), 0.0f });
                    if (moving && !own && way.lengthSq() > 4.0f) through.push_back({ otherBody, thing, way, m1, static_cast<u32>(std::ranges::count_if(b.groups, [](i32 g) { return g != 0; })) });
                }

        // ---- things ----
        m_stats.ready = m_stats.broken = 0;
        for (const EntityId e : all)
        {
            BreakableComponent* b = &reg.get<BreakableComponent>(e);
            Thing& t = m_things[e.pack()];
            if (t.known == 0 || t.known != b->known)  // new, or another level that uses the same numbers
            {
                t = Thing{};
                t.known = b->known = ++m_known;
                b->opened = false;
            }
            t.seen = m_frame;
            std::erase_if(t.bodies, [&](const auto& k) { return !scene.isValid(k.second.entity); });  // faded, or somebody took them away
            if (!t.set)
            {
                t.root = e;
                t.set  = setOf(scene, assets, jobs, e, *b);
                if (!t.set) { b->blows.clear(); continue; }  // no mesh yet
                DVec3 p{}; Quat q{};
                placeNow(scene, e, p, q, t.scale);
            }
            t.set->seen = m_frame;
            if (!t.set->ready) handOver(assets, *t.set, wait ? 0.0 : 1.5);
            if (!t.set->ready) continue;
            ++m_stats.ready;
            const Fracture& cut = *t.set->cut;
            if (cut.pieces.size() < 2) { b->blows.clear(); continue; }
            if (!t.begun)
            {
                t.begun = true;
                const auto* rb = reg.tryGet<RigidBodyComponent>(e);
                t.still = !rb || rb->bodyType != RigidBodyType::Dynamic;
                if (rb && follows) t.still = false;
                f32 mean = 0.0f;
                for (const FractureBond& k : cut.bonds) mean += k.area / static_cast<f32>(cut.bonds.size());
                t.health.resize(cut.bonds.size());
                for (usize i = 0; i < t.health.size(); ++i) t.health[i] = b->strength * std::clamp(cut.bonds[i].area / (std::max)(mean, 1e-9f), 0.3f, 1.0f);
                t.mass = rb ? rb->mass : 0.0f;
                if (b->groups.size() != cut.pieces.size()) b->groups.clear();
                if (std::ranges::any_of(b->groups, [](i32 g) { return g != 0; }))  // a saved game, or it broke before we joined
                {
                    const std::vector<i32> gone = b->groups;
                    f32 left = 0.0f;
                    for (usize i = 0; i < gone.size(); ++i) if (gone[i] == 0) left += cut.pieces[i].volume;
                    if (t.mass > 0.0f && left > 0.0f) t.mass *= cut.volume / left;
                    open(scene, t, gone);
                    b = &reg.get<BreakableComponent>(e);
                    if (left <= 0.0f) t.over = true;
                }
            }

            u32 off = 0;
            BreakBlow last{};
            const auto change = [&](const std::vector<i32>& now, std::span<const Reached> why) {
                if (t.pieces.empty())
                {
                    if (std::ranges::all_of(now, [](i32 g) { return g == 0; })) return;
                    open(scene, t, {});
                }
                const u32 n = regroup(scene, t, now, why);
                off += n;
                if (n) { last = why.back().blow; t.again = 0.08f; }
                b = &reg.get<BreakableComponent>(e); };
            if (follows)
            {
                b->blows.clear();
                if (b->groups.size() == cut.pieces.size() && b->groups != t.groups && !(t.groups.empty() && std::ranges::all_of(b->groups, [](i32 g) { return g == 0; })))
                {
                    DVec3 p{}; Quat q{}; Vec3 s{};
                    placeNow(scene, e, p, q, s);
                    const std::vector<i32> now = b->groups;
                    change(now, std::array{ Reached{ { p + DVec3(q.rotate(b->hitAt)), 1.0f, 0.0f, b->hitPush, 0.0f }, cut.size * 3.0f } });
                }
            }
            else if (!t.over)
            {
                const std::vector<BreakableComponent::Blow> blows = std::move(b->blows);
                b->blows.clear();
                std::vector<Reached> reached;  // all blows of a frame at first, then once what is still connected
                for (const BreakableComponent::Blow& w : blows)
                {
                    const BreakBlow blow{ w.at, w.damage, w.radius, w.push, w.burst };
                    if (const f32 reach = strike(scene, t, *b, blow); reach > 0.0f) reached.push_back({ blow, reach });
                }
                if (!reached.empty()) change(connected(t, *b), reached);
                if (b->carries > 0.0f && t.still && !t.pieces.empty() && (t.again -= dt) <= 0.0f && t.again > -1.0f)
                {
                    if (weigh(t, *b)) { t.again = 0.08f; change(connected(t, *b), std::array{ Reached{ { last.at, 0.0f, 0.0f, {}, 0.0f }, 1.0f } }); }
                    else t.again = -1.0f;  // it holds until the next blow
                }
                if (off)
                {
                    // The last piece of something that moves is a piece like the others.
                    if (!t.still && std::ranges::count(t.groups, 0) == 1)
                    {
                        std::vector<i32> now = t.groups;
                        *std::ranges::find(now, 0) = *std::ranges::max_element(now) + 1;
                        off += regroup(scene, t, now, std::array{ Reached{ last, cut.size * 3.0f } });
                        b = &reg.get<BreakableComponent>(e);
                    }
                    b->groups = t.groups;
                    DVec3 p{}; Quat q{}; Vec3 s{};
                    placeNow(scene, e, p, q, s);
                    b->hitAt   = q.conjugate().rotate((last.at - p).toFloat());
                    b->hitPush = last.push;
                }
            }
            if (off)
            {
                if (last.at == DVec3{}) last.at = scene.transform(e).worldPosition;
                m_events.push_back({ e, last.at, off, false, b->sound.id, b->effect.id });
            }
            if (!t.pieces.empty()) { ++m_stats.broken; reg.get<MeshRendererComponent>(e).shown = kNothingShown; }
            if (!t.over && !t.groups.empty() && std::ranges::none_of(t.groups, [](i32 g) { return g == 0; })) t.over = true;
            if (t.over && !follows && t.gone >= 0.0f && (t.gone += dt) > 1.0f)  // a little later: other computers hear first how it broke
            {
                t.gone = -1.0f;
                m_events.push_back({ e, scene.transform(e).worldPosition, 0, true, 0, 0 });
            }
        }
        // Who broke through goes on, slower by what was carried along.
        for (const Through& h : through)
        {
            auto* rb = scene.isValid(h.body) ? reg.tryGet<RigidBodyComponent>(h.body) : nullptr;
            const auto it = m_things.find(h.thing.pack());
            if (!rb || it == m_things.end() || !it->second.set || !it->second.set->ready) continue;
            const Thing& t = it->second;
            const u32 now = static_cast<u32>(std::ranges::count_if(t.groups, [](i32 g) { return g != 0; }));
            if (now <= h.before) continue;
            f32 carried = 0.0f;
            for (const auto& [g, body] : t.bodies) if (scene.isValid(body.entity) && (scene.transform(body.entity).position - scene.transform(h.body).position).toFloat().length() < t.set->cut->size * 4.0f) for (usize i = 0; i < t.groups.size(); ++i) if (t.groups[i] == g) carried += t.set->cut->pieces[i].volume * 1500.0f;
            rb->linearVelocity += h.speed * (0.9f * h.mass / (h.mass + carried));
        }

        std::erase_if(m_things, [&](const auto& k) { return k.second.seen != m_frame; });
        if (playing) age(scene, dt);
        // Cuts that nobody needs any more give their meshes to the next ones.
        for (auto it = m_sets.begin(); it != m_sets.end();)
        {
            Set& s = *it->second;
            if (s.seen + 900 >= m_frame || it->second.use_count() > 1 || s.cutting.valid() || std::ranges::any_of(m_loose, [](const Loose&) { return true; })) { ++it; continue; }
            for (const u64 id : s.skin) if (id) s_free.push_back(id);
            for (const u64 id : s.inside) if (id) s_free.push_back(id);
            it = m_sets.erase(it);
        }
        m_stats.milliseconds = static_cast<f32>(msSince(began));
        m_stats.most = (std::max)(m_stats.most, m_stats.milliseconds);
    }
}
