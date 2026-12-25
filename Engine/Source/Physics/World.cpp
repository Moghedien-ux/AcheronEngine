#include "World.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <cmath>

namespace acheron::physics
{
    using namespace world;

    // =====================================================================================
    // Small matrices
    // =====================================================================================
    Sym3 Sym3::inverse() const noexcept
    {
        const f64 a = static_cast<f64>(yy) * zz - static_cast<f64>(yz) * yz, b = static_cast<f64>(xz) * yz - static_cast<f64>(xy) * zz, c = static_cast<f64>(xy) * yz - static_cast<f64>(xz) * yy;
        const f64 det = xx * a + xy * b + xz * c;
        if (std::abs(det) < 1e-30) return {};
        const f64 i = 1.0 / det;
        Sym3 r;
        r.xx = static_cast<f32>(a * i);
        r.xy = static_cast<f32>(b * i);
        r.xz = static_cast<f32>(c * i);
        r.yy = static_cast<f32>((static_cast<f64>(xx) * zz - static_cast<f64>(xz) * xz) * i);
        r.yz = static_cast<f32>((static_cast<f64>(xy) * xz - static_cast<f64>(xx) * yz) * i);
        r.zz = static_cast<f32>((static_cast<f64>(xx) * yy - static_cast<f64>(xy) * xy) * i);
        return r;
    }

    Sym3 Sym3::turned(const Vec3 (&a)[3]) const noexcept
    {
        // The matrix times each axis, then back out
        const Vec3 x = a[0] * xx + a[1] * xy + a[2] * xz, y = a[0] * xy + a[1] * yy + a[2] * yz, z = a[0] * xz + a[1] * yz + a[2] * zz;
        Sym3 r;
        r.xx = x.x * a[0].x + y.x * a[1].x + z.x * a[2].x;
        r.yy = x.y * a[0].y + y.y * a[1].y + z.y * a[2].y;
        r.zz = x.z * a[0].z + y.z * a[1].z + z.z * a[2].z;
        r.xy = x.x * a[0].y + y.x * a[1].y + z.x * a[2].y;
        r.xz = x.x * a[0].z + y.x * a[1].z + z.x * a[2].z;
        r.yz = x.y * a[0].z + y.y * a[1].z + z.y * a[2].z;
        return r;
    }

    Sym3 Sym3::unturned(const Vec3 (&a)[3]) const noexcept
    {
        const Vec3 x = *this * a[0], y = *this * a[1], z = *this * a[2];
        return { Vec3::dot(x, a[0]), Vec3::dot(y, a[1]), Vec3::dot(z, a[2]), Vec3::dot(x, a[1]), Vec3::dot(x, a[2]), Vec3::dot(y, a[2]) };
    }

    // =====================================================================================
    // Shapes of colliders
    // =====================================================================================
    // T10.1: shapes live in float relative to an anchor near what moves (y = 0, so heights stay absolute); places are double.
    DVec3 snapAnchor(const DVec3& p)
    {
        constexpr f64 kGrid = 256.0;
        return { std::round(p.x / kGrid) * kGrid, 0.0, std::round(p.z / kGrid) * kGrid };
    }

    void worldPlace(const Scene& scene, ecs::EntityId e, DVec3& position, Quat& rotation, Vec3& scale)
    {
        const TransformComponent& tr = scene.registry().get<TransformComponent>(e);
        position = tr.position; rotation = tr.rotation; scale = tr.scale;
        for (ecs::EntityId p = scene.parentOf(e); p && scene.isValid(p); p = scene.parentOf(p))
        {
            const TransformComponent& pt = scene.registry().get<TransformComponent>(p);
            position = pt.position + DVec3(pt.rotation.rotate(position.toFloat() * pt.scale));
            rotation = pt.rotation * rotation;
            scale    = scale * pt.scale;
        }
    }

    namespace
    {
        const content::MeshAsset* meshOf(const Scene& scene, ecs::EntityId e, const ColliderComponent& c)
        {
            if (c.shape != ColliderShape::Hull && c.shape != ColliderShape::Mesh) return nullptr;
            u64 id = c.mesh.id;
            if (!id) if (const auto* r = scene.registry().tryGet<MeshRendererComponent>(e)) id = r->mesh.id;
            const content::MeshAsset* m = scene.mesh(id);
            return m && !m->cpuVertices.empty() && m->cpuIndices.size() >= 3 ? m : nullptr;
        }

        f32 solid(f32 v) { return std::abs(v) < 0.01f ? (v < 0.0f ? -0.01f : 0.01f) : v; }
        bool same(const Quat& a, const Quat& b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; }
        bool same(const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
        bool same(const ColliderComponent& a, const ColliderComponent& b)
        {
            return a.shape == b.shape && same(a.halfExtents, b.halfExtents) && a.radius == b.radius && a.height == b.height && same(a.offset, b.offset) && a.isTrigger == b.isTrigger &&
                   a.mesh.id == b.mesh.id && a.layer == b.layer && a.material == b.material && a.fromAbove == b.fromAbove;
        }
        bool meets(const AABB& a, const AABB& b)
        {
            return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y && a.min.z <= b.max.z && a.max.z >= b.min.z;
        }
        AABB grown(const AABB& b, f32 by) { return { b.min - Vec3(by), b.max + Vec3(by) }; }
    }

    void makeShape(const Scene& scene, ecs::EntityId e, const ColliderComponent& c, const DVec3& position, const Quat& rotation, const Vec3& scale, const DVec3& anchor,
                   bool moves, Shape& out, ShapeHold& hold)
    {
        const Vec3 s{ (std::max)(std::abs(scale.x), 0.01f), (std::max)(std::abs(scale.y), 0.01f), (std::max)(std::abs(scale.z), 0.01f) };
        const Quat rot = rotation.normalized();
        out.axes[0] = rot.rotate({ 1, 0, 0 }).normalized();
        out.axes[1] = rot.rotate({ 0, 1, 0 }).normalized();
        out.axes[2] = rot.rotate({ 0, 0, 1 }).normalized();
        const Vec3 at = (position - anchor).toFloat();
        out.center     = at + out.out(c.offset * s);
        out.half       = c.halfExtents * s;
        out.radius     = c.radius * (std::max)({ s.x, s.y, s.z });
        out.halfHeight = (std::max)(0.0f, c.height * s.y * 0.5f - out.radius);
        out.hull = nullptr;
        out.mesh = nullptr;
        out.fromAbove = c.fromAbove;
        switch (c.shape)
        {
        case ColliderShape::Sphere:  out.kind = Shape::Kind::Ball; break;
        case ColliderShape::Capsule: out.kind = Shape::Kind::Capsule; break;
        case ColliderShape::Hull:
        case ColliderShape::Mesh:
        {
            out.kind = Shape::Kind::Box;
            const content::MeshAsset* mesh = meshOf(scene, e, c);
            if (!mesh) break;
            const Vec3 real{ solid(scale.x), solid(scale.y), solid(scale.z) };
            out.origin = at + out.out(c.offset * s);
            out.scale  = real;
            if (c.shape == ColliderShape::Mesh && !moves) { hold.mesh = collisionMeshOf(*mesh); out.mesh = hold.mesh.get(); }
            if (out.mesh && out.mesh->triangles()) { out.kind = Shape::Kind::Mesh; out.center = out.origin + out.out((out.mesh->bounds.min + out.mesh->bounds.max) * 0.5f * real); break; }
            out.mesh = nullptr;
            hold.hull  = hullOf(*mesh, real);
            out.hull   = hold.hull.get();
            out.kind   = Shape::Kind::Hull;
            out.center = out.origin + out.out(out.hull->center);
            break;
        }
        default: out.kind = Shape::Kind::Box; break;
        }
        out.measure();
    }

    void World::place(Slot& s)
    {
        makeShape(*scene, s.entity, s.made, s.position, s.rotation, s.scale, anchor, s.hullOnly, s.shape, s.hold);
        s.bounds = s.shape.bounds;
        if (s.body == kNone || !bodies[s.body].dynamic || !bodies[s.body].rb || bodies[s.body].rb->sleeping) return;
        // As far as it may be asked for: see touchPair
        const f32 more = (std::min)(bodies[s.body].rb->linearVelocity.length() / 60.0f, bodies[s.body].thin * 0.25f);
        s.bounds = { s.bounds.min - Vec3(more), s.bounds.max + Vec3(more) };
    }

    // =====================================================================================
    // Trees. What stands still lies in a few trees of very different size: new ones make a small tree, and trees of nearly the same
    // size become one (as in log-structured storage), so that a new crate does not cost the tree of the whole level.
    // =====================================================================================
    void World::drop(u32 i)
    {
        Slot& s = slots[i];
        s.stamp = ++m_stamp;  // no tree knows it any more
        s.in    = Slot::In::None;
    }

    void World::stillInsert(std::vector<u32>& fresh)
    {
        std::erase_if(fresh, [&](u32 i) { return !slots[i].entity || slots[i].in != Slot::In::None || slots[i].trigger; });
        if (fresh.empty()) return;
        std::sort(fresh.begin(), fresh.end());
        fresh.erase(std::unique(fresh.begin(), fresh.end()), fresh.end());
        Trees t;
        for (const u32 i : fresh)
        {
            slots[i].in    = Slot::In::Still;
            slots[i].stamp = ++m_stamp;
            t.slots.push_back(i);
            t.stamps.push_back(m_stamp);
            t.boxes.push_back(slots[i].bounds);
        }
        usize all = 0;
        for (const Trees& o : m_still) all += o.slots.size();
        const bool waste = all > static_cast<usize>(colliders) * 2 + 256;  // most of it is gone
        while (!m_still.empty() && (waste || m_still.back().slots.size() < t.slots.size() * 2))
        {
            const Trees& o = m_still.back();
            for (u32 i = 0; i < o.slots.size(); ++i)
                if (alive(o, i)) { t.slots.push_back(o.slots[i]); t.stamps.push_back(o.stamps[i]); t.boxes.push_back(o.boxes[i]); }
            m_still.pop_back();
        }
        t.tree.build(t.boxes);
        m_still.push_back(std::move(t));
        fresh.clear();
    }

    void World::rebuildMoving()
    {
        m_movingDirty = false;
        m_moving.boxes.clear(); m_moving.slots.clear(); m_moving.stamps.clear();
        for (u32 i = 0; i < slots.size(); ++i)
        {
            Slot& s = slots[i];
            if (!s.entity || s.trigger || s.in != Slot::In::Moving) continue;
            s.stamp = ++m_stamp;
            m_moving.slots.push_back(i);
            m_moving.stamps.push_back(m_stamp);
            m_moving.boxes.push_back(s.bounds);
        }
        m_moving.tree.build(m_moving.boxes);
    }

    void World::disturb(const AABB& box) { m_disturbed.push_back(grown(box, 0.05f)); }

    void World::wake(u32 i)
    {
        Body& b = bodies[i];
        if (!b.dynamic || !b.rb) return;
        b.rb->sleeping   = false;
        b.rb->sleepTimer = 0.0f;
        for (u32 k = b.first; k != kNone; k = slots[k].next)
            if (!slots[k].trigger && slots[k].in != Slot::In::Moving) { drop(k); slots[k].in = Slot::In::Moving; m_movingDirty = true; }
    }

    // =====================================================================================
    // From the scene
    // =====================================================================================
    void World::settle(Body& b)
    {
        b.remass   = false;
        b.madeMass = b.rb->mass;
        b.madeFrozen = b.rb->freezeRotation;
        b.madeOffset = b.rb->massOffset;
        b.thin     = 1e30f;
        f32 total = 0.0f;
        const DVec3 at = b.position;
        const Vec3 base = (at - anchor).toFloat();
        struct Part { f32 mass; Vec3 middle; Sym3 inertia; };
        static thread_local std::vector<Part> parts;
        parts.clear();
        for (u32 k = b.first; k != kNone; k = slots[k].next)
        {
            const Slot& s = slots[k];
            if (s.trigger) continue;
            const Shape& h = s.shape;
            Part p{ 0.0f, h.center - base, {} };
            f32 volume = 0.0f;
            switch (h.kind)
            {
            case Shape::Kind::Ball:
                volume = 4.18879f * h.radius * h.radius * h.radius;
                p.inertia.xx = p.inertia.yy = p.inertia.zz = 0.4f * h.radius * h.radius;
                break;
            case Shape::Kind::Capsule:
            {
                const f32 r = h.radius, l = h.halfHeight * 2.0f, tube = kPi * r * r * l, ends = 4.18879f * r * r * r;
                volume = tube + ends;
                const f32 mt = tube / volume, me = ends / volume;
                const f32 along = mt * 0.5f * r * r + me * 0.4f * r * r;
                const f32 across = mt * (0.25f * r * r + l * l / 12.0f) + me * (0.4f * r * r + 0.25f * l * l + 0.375f * l * r);
                p.inertia = Sym3{ across, along, across, 0, 0, 0 }.turned(h.axes);
                break;
            }
            case Shape::Kind::Hull:
                volume = h.hull->volume;
                p.inertia = Sym3{ h.hull->inertia[0], h.hull->inertia[1], h.hull->inertia[2], h.hull->inertia[3], h.hull->inertia[4], h.hull->inertia[5] }.turned(h.axes);
                break;
            default:
            {
                const Vec3 q = h.half * h.half;
                volume = 8.0f * h.half.x * h.half.y * h.half.z;
                p.inertia = Sym3{ (q.y + q.z) / 3.0f, (q.x + q.z) / 3.0f, (q.x + q.y) / 3.0f, 0, 0, 0 }.turned(h.axes);
                break;
            }
            }
            p.mass = (std::max)(volume, 1e-9f) * s.density;
            total += p.mass;
            b.thin = (std::min)(b.thin, h.thinnest());
            parts.push_back(p);
        }
        b.middle = {};
        b.mass   = b.rb->mass > 1e-4f ? b.rb->mass : (std::max)(total, 1e-3f);
        b.invMass = b.dynamic ? 1.0f / b.mass : 0.0f;
        b.invInertia = {};
        if (parts.empty()) { b.thin = 0.1f; if (!b.rb->freezeRotation && b.dynamic) b.invInertia.xx = b.invInertia.yy = b.invInertia.zz = b.invMass * 10.0f; return; }
        Vec3 middle{};
        for (Part& p : parts) { p.mass *= b.mass / total; middle += p.middle * (p.mass / b.mass); }
        Vec3 axes[3]{ b.rotation.rotate({ 1, 0, 0 }), b.rotation.rotate({ 0, 1, 0 }), b.rotation.rotate({ 0, 0, 1 }) };
        b.middle = { Vec3::dot(middle, axes[0]), Vec3::dot(middle, axes[1]), Vec3::dot(middle, axes[2]) };
        b.middle += b.rb->massOffset;  // T25.2
        if (!b.dynamic || b.rb->freezeRotation) return;
        Sym3 sum;
        for (const Part& p : parts)
        {
            const Vec3 r = p.middle - middle;
            const Sym3& i = p.inertia;
            sum += { p.mass * (i.xx + r.y * r.y + r.z * r.z), p.mass * (i.yy + r.x * r.x + r.z * r.z), p.mass * (i.zz + r.x * r.x + r.y * r.y),
                     p.mass * (i.xy - r.x * r.y), p.mass * (i.xz - r.x * r.z), p.mass * (i.yz - r.y * r.z) };
        }
        // Needles spin up from nothing: around no axis less than a little of the whole.
        const f32 least = (sum.xx + sum.yy + sum.zz) * 0.01f + b.mass * 1e-6f;
        sum.xx += least; sum.yy += least; sum.zz += least;
        b.invInertia = sum.unturned(axes).inverse();
    }

    void World::sync(Scene& s, f32 dt)
    {
        ecs::Registry& reg = s.registry();
        const bool first = scene != &s || !live;
        if (first)
        {
            *this = World{};
            scene = &s;
            live  = true;
        }
        ++m_sync;

        // The anchor follows what moves, but not back and forth on a border.
        bool found = false;
        DVec3 near_{};
        reg.each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId, CharacterControllerComponent&, TransformComponent& tr) { if (!found) { near_ = tr.position; found = true; } });
        if (!found)
            reg.each<RigidBodyComponent, TransformComponent>([&](ecs::EntityId, RigidBodyComponent& rb, TransformComponent& tr) { if (!found && rb.bodyType == RigidBodyType::Dynamic) { near_ = tr.position; found = true; } });
        const DVec3 d = near_ - anchor;
        const bool shifted = found && (first || std::abs(d.x) > 300.0 || std::abs(d.z) > 300.0);
        if (shifted) anchor = snapAnchor(near_);
        if (shifted && !first) { m_still.clear(); m_asleep.clear(); for (JointState* j : m_jointOrder) j->seen = 0; }

        const bool rulesChanged = m_rules != rulesRevision();
        m_rules = rulesRevision();
        const PhysicsRules& rule = rules();

        // Bodies first: colliders below them need to know them.
        reg.each<RigidBodyComponent, TransformComponent>([&](ecs::EntityId e, RigidBodyComponent& rb, TransformComponent& tr) {
            if (m_bodyOf.size() <= e.index) m_bodyOf.resize(static_cast<usize>(e.index) + 64, kNone);
            u32& at = m_bodyOf[e.index];
            if (at != kNone && !(bodies[at].entity == e)) { bodies[at].seen = 0; at = kNone; }
            if (at == kNone)
            {
                if (m_freeBodies.empty()) { at = static_cast<u32>(bodies.size()); bodies.emplace_back(); }
                else { at = m_freeBodies.back(); m_freeBodies.pop_back(); bodies[at] = Body{}; }
                bodies[at].entity = e;
            }
            Body& b = bodies[at];
            b.seen = m_sync;
            b.rb = &rb;
            b.tr = &tr;
            b.first = kNone;
            b.slots = 0;
            b.held  = false;
            const bool dynamic = rb.bodyType == RigidBodyType::Dynamic;
            if (b.dynamic != dynamic) { b.dynamic = dynamic; b.remass = true; }
            Vec3 scale = tr.scale;
            b.position = tr.position;
            b.rotation = tr.rotation.normalized();
            const ecs::EntityId parent = s.parentOf(e);
            b.child = parent && s.isValid(parent);
            if (b.child)
            {
                worldPlace(s, e, b.position, b.rotation, scale);
                b.rotation = b.rotation.normalized();
                worldPlace(s, parent, b.parentPosition, b.parentRotation, b.parentScale);
            }
            if (rb.mass != b.madeMass || rb.freezeRotation != b.madeFrozen || !(rb.massOffset == b.madeOffset)) b.remass = true;
            if (dynamic && rb.sleeping && rb.linearVelocity.lengthSq() + rb.angularVelocity.lengthSq() + rb.forceAccum.lengthSq() + rb.torqueAccum.lengthSq() > 0.0f)
            {
                rb.sleeping   = false;  // it stands still, so somebody put that there
                rb.sleepTimer = 0.0f;
            }
        });

        triggers.clear();
        colliders = 0;
        m_movingDirty |= shifted;
        reg.each<ColliderComponent, TransformComponent>([&](ecs::EntityId e, ColliderComponent& col, TransformComponent& tr) {
            if (const auto* cc = reg.tryGet<CharacterControllerComponent>(e); cc && cc->seated) return;  // T25.2
            if (const auto* b = reg.tryGet<BreakableComponent>(e); b && b->opened) return;  // T25.9: its pieces have their own
            ++colliders;
            if (m_slotOf.size() <= e.index) m_slotOf.resize(static_cast<usize>(e.index) + 64, kNone);
            u32& at = m_slotOf[e.index];
            if (at != kNone && !(slots[at].entity == e)) { slots[at].seen = 0; at = kNone; }
            const bool fresh = at == kNone;
            if (fresh)
            {
                if (m_freeSlots.empty()) { at = static_cast<u32>(slots.size()); slots.emplace_back(); }
                else { at = m_freeSlots.back(); m_freeSlots.pop_back(); const u32 stamp = slots[at].stamp; slots[at] = Slot{}; slots[at].stamp = stamp; }
                slots[at].entity = e;
            }
            const u32 index = at;
            Slot& c = slots[index];
            c.seen = m_sync;
            c.next = kNone;

            DVec3 position = tr.position;
            Quat rotation = tr.rotation;
            Vec3 scale = tr.scale;
            u32 owner = bodyOf(e);
            if (owner != kNone && !(bodies[owner].entity == e)) owner = kNone;
            if (const ecs::EntityId parent = s.parentOf(e); parent && s.isValid(parent))
            {
                worldPlace(s, e, position, rotation, scale);
                for (ecs::EntityId p = parent; owner == kNone && p && s.isValid(p); p = s.parentOf(p))
                    if (const u32 b = bodyOf(p); b != kNone && bodies[b].entity == p) owner = b;
            }
            Body* body = owner != kNone ? &bodies[owner] : nullptr;
            const bool dynamic = body && body->dynamic;
            const bool hullOnly = dynamic || col.isTrigger;
            u64 revision = 0;
            if (col.shape == ColliderShape::Hull || col.shape == ColliderShape::Mesh)
                if (const auto* m = meshOf(s, e, col)) revision = m->revision * 31 + m->id + 1;

            const bool other = fresh || !same(c.made, col) || c.hullOnly != hullOnly || c.meshRevision != revision || c.body != owner;
            const bool movedNow = fresh || !(c.position == position) || !same(c.rotation, rotation) || !same(c.scale, scale);
            if (body && other) body->remass = true;
            if (body && movedNow && !fresh && !same(c.scale, scale)) body->remass = true;
            if (other || rulesChanged)
            {
                const PhysicsMaterial* m = rule.find(col.material);
                c.density = m ? m->density : 650.0f;
                c.layer   = (std::min)(col.layer, kLayers - 1);
                c.controller = reg.has<CharacterControllerComponent>(e);
                if (body && m) body->remass = true;
            }
            {
                const PhysicsMaterial* m = col.material.empty() ? nullptr : rule.find(col.material);
                c.friction    = m ? m->friction : body ? body->rb->friction : 0.5f;
                c.restitution = m ? m->restitution : body ? body->rb->restitution : 0.2f;
            }
            const auto* piece = reg.tryGet<PieceComponent>(e);
            c.whole = piece ? piece->root : ecs::kNullEntity;
            c.fresh = piece && piece->fresh;
            const bool awake = dynamic && !body->rb->sleeping;
            const AABB old = c.bounds;
            if (other || movedNow || shifted)
            {
                const DVec3 was = c.position;
                const Quat wasTurned = c.rotation;
                if (other) c.made = col;
                c.hullOnly = hullOnly;
                c.meshRevision = revision;
                c.body = owner;
                c.position = position;
                c.rotation = rotation;
                c.scale = scale;
                c.velocity = {};
                c.turning  = {};
                place(c);
                if (!fresh && movedNow && !dynamic && dt > 1e-5f)
                {
                    const Vec3 way = (position - was).toFloat();
                    if (way.lengthSq() < 4.0f)  // farther: it was put somewhere else
                    {
                        c.velocity = way / dt;
                        Quat turn = rotation.normalized() * wasTurned.normalized().conjugate();
                        if (turn.w < 0.0f) turn = { -turn.x, -turn.y, -turn.z, -turn.w };
                        const Vec3 v{ turn.x, turn.y, turn.z };
                        const f32 l = v.length();
                        if (l > 1e-6f) c.turning = v * (2.0f * std::atan2(l, turn.w) / (l * dt));
                    }
                }
                if (!awake && !col.isTrigger && !first && !shifted)
                {
                    if (!fresh) disturb(old);
                    if (!(fresh && dynamic)) disturb(c.bounds);
                }
            }
            else { c.velocity = {}; c.turning = {}; }
            c.moved = movedNow && !fresh;
            if (c.trigger != col.isTrigger) { drop(index); c.trigger = col.isTrigger; }

            if (body)
            {
                c.next = body->first;
                body->first = index;
                if (!c.trigger) ++body->slots;
            }
            if (c.trigger) { triggers.push_back(index); return; }

            // Which tree: what moved in this frame moves on, mostly.
            const Slot::In want = awake || (!dynamic && c.moved) ? Slot::In::Moving : Slot::In::Still;
            if (want == Slot::In::Moving)
            {
                if (c.in != Slot::In::Moving) { drop(index); c.in = Slot::In::Moving; m_movingDirty = true; }
            }
            else if (c.in != Slot::In::Still || movedNow || other || shifted)
            {
                if (c.in == Slot::In::Moving) m_movingDirty = true;
                drop(index);
                m_fresh.push_back(index);
            }
        });

        // What is gone
        for (u32 i = 0; i < slots.size(); ++i)
        {
            Slot& c = slots[i];
            if (!c.entity || c.seen == m_sync) continue;
            if (!c.trigger) { if (c.in == Slot::In::Moving) m_movingDirty = true; disturb(c.bounds); }
            if (c.entity.index < m_slotOf.size() && m_slotOf[c.entity.index] == i) m_slotOf[c.entity.index] = kNone;
            drop(i);
            c.entity = ecs::kNullEntity;
            c.hold = {};
            m_freeSlots.push_back(i);
        }
        for (u32 i = 0; i < bodies.size(); ++i)
        {
            Body& b = bodies[i];
            if (!b.entity) continue;
            if (b.seen != m_sync)
            {
                if (b.entity.index < m_bodyOf.size() && m_bodyOf[b.entity.index] == i) m_bodyOf[b.entity.index] = kNone;
                b = Body{};
                m_freeBodies.push_back(i);
                continue;
            }
            if (b.remass) settle(b);
        }
        stillInsert(m_fresh);
        if (m_movingDirty) rebuildMoving();
        else
        {
            for (u32 i = 0; i < m_moving.slots.size(); ++i) m_moving.boxes[i] = slots[m_moving.slots[i]].bounds;
            m_moving.tree.refit(m_moving.boxes);
        }

        // When something that stood is moved or taken away, what sleeps next to it wakes up.
        if (!m_disturbed.empty())
        {
            static thread_local std::vector<u32> up;
            up.clear();
            for (const AABB& box : m_disturbed)
                around(box, [&](u32 i) { const Slot& c = slots[i]; if (c.body != kNone && c.in == Slot::In::Still && bodies[c.body].dynamic && meets(c.bounds, box)) up.push_back(c.body); });
            m_disturbed.clear();
            for (const u32 b : up) wake(b);
            if (m_movingDirty) rebuildMoving();
        }
        syncJoints(s);
        m_terrain = false;
        reg.each<TerrainComponent>([&](ecs::EntityId, TerrainComponent&) { m_terrain = true; });
        reg.each<LargeTerrainComponent>([&](ecs::EntityId, LargeTerrainComponent&) { m_terrain = true; });
    }

    // =====================================================================================
    // Joints of the scene
    // =====================================================================================
    void World::syncJoints(Scene& s)
    {
        ecs::Registry& reg = s.registry();
        m_jointOrder.clear();
        m_apart.clear();
        const auto owner = [&](ecs::EntityId e) {
            for (; e && s.isValid(e); e = s.parentOf(e)) if (const u32 b = bodyOf(e); b != kNone && bodies[b].entity == e) return b;
            return kNone;
        };
        reg.each<JointComponent, TransformComponent>([&](ecs::EntityId e, JointComponent& j, TransformComponent&) {
            if (j.broken) return;
            const ecs::EntityId partner = s.find(j.other);
            const u32 a = owner(e), b = partner ? owner(partner) : kNone;
            if (a == kNone || a == b || (j.other.isValid() && !partner)) return;
            const auto [it, fresh] = m_joints.try_emplace(e.pack());
            JointState& t = it->second;
            const bool other = fresh || t.a != a || t.b != b || t.seen == 0;
            t.seen   = m_sync;
            t.joint  = &j;
            t.entity = e;
            t.a = a;
            t.b = b;
            const Body &ba = bodies[a];
            // The frame in the first body: x along the axis
            DVec3 position{};
            Quat rotation{};
            Vec3 scale{};
            worldPlace(s, e, position, rotation, scale);
            const DVec3 at = position + DVec3(rotation.rotate(j.anchor * scale));
            const Vec3 axis = (j.axis.lengthSq() > 1e-8f ? j.axis : Vec3{ 0, 1, 0 }).normalized();  // all in the space of the entity, so that it turns with it
            Vec3 side = std::abs(axis.y) < 0.9f ? Vec3::cross(axis, { 0, 1, 0 }) : Vec3::cross(axis, { 1, 0, 0 });
            side = side.normalized();
            const Vec3 up = Vec3::cross(axis, side);
            // Rotation whose x, y, z are axis, up, side (left-handed like the rest: x cross y = z)
            const Vec3 z = Vec3::cross(axis, up);
            Quat frame;
            {
                const f32 tr = axis.x + up.y + z.z;
                if (tr > 0.0f) { const f32 q = std::sqrt(tr + 1.0f) * 2.0f; frame = { (up.z - z.y) / q, (z.x - axis.z) / q, (axis.y - up.x) / q, q * 0.25f }; }
                else if (axis.x > up.y && axis.x > z.z) { const f32 q = std::sqrt(1.0f + axis.x - up.y - z.z) * 2.0f; frame = { q * 0.25f, (axis.y + up.x) / q, (z.x + axis.z) / q, (up.z - z.y) / q }; }
                else if (up.y > z.z) { const f32 q = std::sqrt(1.0f + up.y - axis.x - z.z) * 2.0f; frame = { (axis.y + up.x) / q, q * 0.25f, (up.z + z.y) / q, (z.x - axis.z) / q }; }
                else { const f32 q = std::sqrt(1.0f + z.z - axis.x - up.y) * 2.0f; frame = { (z.x + axis.z) / q, (up.z + z.y) / q, q * 0.25f, (axis.y - up.x) / q }; }
                frame = (rotation * frame).normalized();
            }
            const Quat backA = ba.rotation.conjugate();
            t.pointA = backA.rotate((at - ba.position).toFloat());
            t.turnA  = (backA * frame).normalized();
            DVec3 its{};  // what the second end hangs on
            Quat itsTurn{};
            if (b != kNone) { its = bodies[b].position; itsTurn = bodies[b].rotation; }
            else if (partner) { Vec3 unused{}; worldPlace(s, partner, its, itsTurn, unused); }
            if (!j.held)
            {
                j.held = true;
                DVec3 end = at;
                if (j.kind == JointKind::Distance && partner) { Quat q{}; Vec3 v{}; worldPlace(s, partner, end, q, v); }
                j.heldLength = static_cast<f32>((end - at).length());
                j.heldWorld  = end;
                j.heldPoint  = itsTurn.conjugate().rotate((end - its).toFloat());
                j.heldTurn   = (itsTurn.conjugate() * frame).normalized();
            }
            const JointComponent& w = t.before;
            if (!fresh && (w.limited != j.limited || w.low != j.low || w.high != j.high || w.spring != j.spring || w.springDamping != j.springDamping || w.target != j.target ||
                           w.motor != j.motor || w.motorSpeed != j.motorSpeed || w.motorForce != j.motorForce || w.breakForce != j.breakForce))
                for (const u32 x : { a, b }) if (x != kNone && bodies[x].dynamic && bodies[x].rb->sleeping) wake(x);
            t.before = j;
            if (other) { t.push = {}; t.turn = {}; t.brake = {}; t.low = t.high = t.motor = t.spring = t.last = 0.0f; }
            if (b != kNone)   { t.pointB = j.heldPoint; t.turnB = j.heldTurn; }
            else if (partner) { t.pointB = (its - anchor).toFloat() + itsTurn.rotate(j.heldPoint); t.turnB = (itsTurn * j.heldTurn).normalized(); }
            else              { t.pointB = (j.heldWorld - anchor).toFloat(); t.turnB = j.heldTurn; }
            if (!j.collide && b != kNone) m_apart.insert(static_cast<u64>((std::min)(a, b)) << 32 | (std::max)(a, b));
            m_jointOrder.push_back(&t);
            bodies[a].held = true;
            if (b != kNone) bodies[b].held = true;
        });
        if (m_joints.size() != m_jointOrder.size())
            std::erase_if(m_joints, [&](const auto& p) {
                if (p.second.seen == m_sync) return false;
                for (const u32 b : { p.second.a, p.second.b }) if (b != kNone && b < bodies.size() && bodies[b].entity) wake(b);  // it may fall now
                return true;
            });
    }
}
