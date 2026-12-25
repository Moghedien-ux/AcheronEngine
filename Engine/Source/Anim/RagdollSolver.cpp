#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/Ragdoll.h>
#include <Acheron/World/Combat.h>
#include "../Physics/Collide.h"
#include <algorithm>
#include <array>
#include <cmath>

// T23.4: the body of a character and what moves it.

namespace acheron::anim
{
    using namespace content;

    namespace
    {
        Vec3 logOf(Quat q)  // axis times angle, the short way
        {
            if (q.w < 0.0f) q = { -q.x, -q.y, -q.z, -q.w };
            const Vec3 v{ q.x, q.y, q.z };
            const f32 s = v.length();
            return s < 1e-6f ? v * 2.0f : v * (2.0f * std::atan2(s, q.w) / s);
        }
        Quat expOf(const Vec3& v)
        {
            const f32 a = v.length();
            if (a < 1e-6f) return Quat{ v.x * 0.5f, v.y * 0.5f, v.z * 0.5f, 1.0f }.normalized();
            const f32 s = std::sin(a * 0.5f) / a;
            return { v.x * s, v.y * s, v.z * s, std::cos(a * 0.5f) };
        }
        Quat fromTo(const Vec3& a, const Vec3& b)  // both of length 1
        {
            const f32 d = Vec3::dot(a, b);
            if (d < -0.9999f) return Quat::fromAxisAngle(std::abs(a.x) < 0.8f ? Vec3::cross(a, { 1, 0, 0 }) : Vec3::cross(a, { 0, 1, 0 }), kPi);
            const Vec3 c = Vec3::cross(a, b);
            return Quat{ c.x, c.y, c.z, 1.0f + d }.normalized();
        }

        // The axes along which places spread most, most first (Jacobi).
        Quat mainAxes(const std::vector<Vec3>& points)
        {
            f32 a[3][3]{}, e[3][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
            for (const Vec3& p : points) for (i32 i = 0; i < 3; ++i) for (i32 j = 0; j < 3; ++j) a[i][j] += p[i] * p[j];
            for (i32 round = 0; round < 24; ++round)
            {
                i32 p = 0, q = 1;
                if (std::abs(a[0][2]) > std::abs(a[p][q])) q = 2;
                if (std::abs(a[1][2]) > std::abs(a[p][q])) { p = 1; q = 2; }
                if (std::abs(a[p][q]) < 1e-9f) break;
                const f32 th = 0.5f * std::atan2(2.0f * a[p][q], a[q][q] - a[p][p]), c = std::cos(th), s = std::sin(th);
                for (i32 k = 0; k < 3; ++k) { const f32 x = a[k][p], y = a[k][q]; a[k][p] = c * x - s * y; a[k][q] = s * x + c * y; }
                for (i32 k = 0; k < 3; ++k) { const f32 x = a[p][k], y = a[q][k]; a[p][k] = c * x - s * y; a[q][k] = s * x + c * y; }
                for (i32 k = 0; k < 3; ++k) { const f32 x = e[k][p], y = e[k][q]; e[k][p] = c * x - s * y; e[k][q] = s * x + c * y; }
            }
            i32 order[3] = { 0, 1, 2 };
            std::sort(order, order + 3, [&](i32 l, i32 r) { return a[l][l] > a[r][r]; });
            const auto column = [&](i32 k) { return Vec3{ e[0][order[k]], e[1][order[k]], e[2][order[k]] }.normalized(); };
            const Vec3 x = column(0), y = column(1), z = Vec3::cross(x, y);
            Mat4 m;
            m.m._11 = x.x; m.m._12 = x.y; m.m._13 = x.z;
            m.m._21 = y.x; m.m._22 = y.y; m.m._23 = y.z;
            m.m._31 = z.x; m.m._32 = z.y; m.m._33 = z.z;
            return world::rotationOf(m);
        }

        void closestOnSegments(const Vec3& p1, const Vec3& d1, const Vec3& p2, const Vec3& d2, f32& s, f32& t)
        {
            const Vec3 r = p1 - p2;
            const f32 a = d1.lengthSq(), e = d2.lengthSq(), f = Vec3::dot(d2, r), c = Vec3::dot(d1, r), b = Vec3::dot(d1, d2), den = a * e - b * b;
            s = den > 1e-9f ? std::clamp((b * f - c * e) / den, 0.0f, 1.0f) : 0.5f;
            t = e > 1e-9f ? (b * s + f) / e : 0.0f;
            t = std::clamp(t, 0.0f, 1.0f);
            s = a > 1e-9f ? std::clamp((b * t - c) / a, 0.0f, 1.0f) : 0.0f;
        }
    }

    // =====================================================================================
    // The body
    // =====================================================================================
    RagdollModel makeRagdoll(const SkeletonAsset& skel, std::span<const world::BodyCapsule> capsules, std::span<const AnimClipAsset* const> clips, const RigAsset* rig, f32 mass)
    {
        RagdollModel out;
        out.limbs = limbsOf(skel);
        const usize bones = skel.bones.size();
        out.bodyOf.assign(bones, -1);
        if (rig) out.rig = rig->revision;
        const Limbs& limbs = out.limbs;
        const auto up = [&](i32 b) { return b >= 0 ? skel.bones[static_cast<usize>(b)].parentIndex : -1; };
        const auto above = [&](i32 a, i32 b) { for (i32 p = up(b); p >= 0; p = up(p)) if (p == a) return true; return false; };
        const auto important = [&](i32 b) {
            bool yes = b == limbs.hips || b == limbs.head;
            for (i32 k = 0; k < 2; ++k) for (const Limbs::Limb& l : { limbs.arms[k], limbs.legs[k] }) yes |= b == l.upper || b == l.middle || b == l.end;
            return yes; };

        struct Found { i32 bone; Vec3 a, b; f32 radius, volume; };
        std::vector<Found> found;
        f32 volume = 0.0f;
        for (const world::BodyCapsule& c : capsules)
        {
            if (c.joint >= bones || c.radius <= 1e-4f || above(static_cast<i32>(c.joint), limbs.hips)) continue;
            const f32 v = kPi * c.radius * c.radius * ((c.b - c.a).length() + c.radius * 4.0f / 3.0f);
            found.push_back({ static_cast<i32>(c.joint), c.a, c.b, c.radius, v });
            volume += v;
        }
        // Small parts go with the one they hang on (fingers, a jaw), unless they reach far beyond it (the end of a tail).
        const f32 tall = limbs.hips >= 0 ? std::abs(skel.bones[static_cast<usize>(limbs.hips)].inverseBindMatrix.inverse().getTranslation().y) : std::cbrt(volume);
        std::sort(found.begin(), found.end(), [](const Found& l, const Found& r) { return l.bone < r.bone; });
        std::vector<Found> kept;
        for (const Found& f : found)
        {
            bool keep = important(f.bone) || f.volume >= volume * 0.003f;
            const Found* on = nullptr;
            for (i32 p = up(f.bone); p >= 0 && !on; p = up(p)) for (const Found& k : kept) if (k.bone == p) on = &k;
            for (const Vec3& end : { f.a, f.b })
                if (on && !keep)
                {
                    const Vec3 d = on->b - on->a;
                    const f32 t = d.lengthSq() > 1e-9f ? std::clamp(Vec3::dot(end - on->a, d) / d.lengthSq(), 0.0f, 1.0f) : 0.0f;
                    keep = (end - on->a - d * t).length() + f.radius - on->radius > tall * 0.10f;
                }
            if (keep) kept.push_back(f);
        }
        const auto origin = [&](i32 b) { return skel.bones[static_cast<usize>(b)].inverseBindMatrix.inverse().getTranslation(); };
        for (Found& f : kept)  // a hand reaches from the wrist to where its fingers end
        {
            if (f.bone != limbs.arms[0].end && f.bone != limbs.arms[1].end) continue;
            if (rig && rig->body(skel.bones[static_cast<usize>(f.bone)].name)) continue;
            const Vec3 wrist = origin(f.bone);
            std::vector<Vec3> tips;
            for (usize i = 0; i < bones; ++i) if (above(f.bone, static_cast<i32>(i))) if (const Vec3 p = origin(static_cast<i32>(i)); (p - wrist).length() > 1e-3f) tips.push_back(p);
            if (tips.size() < 3) continue;
            Vec3 middle{};
            f32 longest = 0.0f, wide = 0.0f;
            for (const Vec3& p : tips) middle += (p - wrist).normalized();
            middle = middle.normalized();
            for (const Vec3& p : tips) { const f32 l = Vec3::dot(p - wrist, middle); longest = (std::max)(longest, l); wide = (std::max)(wide, (p - wrist - middle * l).length()); }
            f.radius = std::clamp(wide * 0.7f, f.radius * 0.7f, f.radius * 1.3f);
            f.a = wrist + middle * (f.radius * 0.5f);
            f.b = wrist + middle * (std::max)(longest + f.radius * 0.3f, f.radius);
        }
        found = std::move(kept);
        std::sort(found.begin(), found.end(), [&](const Found& l, const Found& r) { return important(l.bone) != important(r.bone) ? important(l.bone) : l.volume > r.volume; });
        if (found.size() > kMostRagdollBodies) found.resize(kMostRagdollBodies);
        if (found.empty()) return out;
        // The hips first, or what most others hang on; then parents before children.
        const auto depth = [&](i32 b) { i32 d = 0; for (i32 p = up(b); p >= 0; p = up(p)) ++d; return d; };
        std::stable_sort(found.begin(), found.end(), [&](const Found& l, const Found& r) {
            if ((l.bone == limbs.hips) != (r.bone == limbs.hips)) return l.bone == limbs.hips;
            return depth(l.bone) < depth(r.bone); });

        std::vector<Mat4> rest(bones);
        std::vector<Quat> restTurn(bones);
        for (usize i = 0; i < bones; ++i) { rest[i] = skel.bones[i].inverseBindMatrix.inverse(); restTurn[i] = world::rotationOf(rest[i]); }

        for (const Found& f : found)
        {
            RagdollBody b;
            b.bone = f.bone;
            const usize bone = static_cast<usize>(f.bone);
            const Vec3 from = skel.bones[bone].inverseBindMatrix.transformPoint(f.a), to = skel.bones[bone].inverseBindMatrix.transformPoint(f.b), line = to - from;
            b.center     = (from + to) * 0.5f;
            b.halfLength = line.length() * 0.5f;
            b.radius     = f.radius;
            b.frame      = b.halfLength > 1e-4f ? fromTo({ 0, 1, 0 }, line.normalized()) : Quat::identity();
            b.mass       = (std::max)(f.volume, volume * 0.01f) * 1000.0f;
            for (i32 p = up(f.bone); p >= 0 && b.parent < 0; p = up(p))
                for (usize k = 0; k < out.bodies.size(); ++k) if (out.bodies[k].bone == p) b.parent = static_cast<i32>(k);
            if (b.parent < 0 && !out.bodies.empty()) b.parent = 0;
            if (b.parent >= 0) b.anchor = skel.bones[static_cast<usize>(out.bodies[static_cast<usize>(b.parent)].bone)].inverseBindMatrix.transformPoint(rest[bone].getTranslation());
            out.bodies.push_back(b);
        }
        // A light part between two heavy ones, or below them on the ground, is hard to solve; none is much lighter than its neighbours.
        for (i32 round = 0; round < 2; ++round)
            for (RagdollBody& b : out.bodies)
                if (b.parent >= 0)
                {
                    RagdollBody& p = out.bodies[static_cast<usize>(b.parent)];
                    b.mass = (std::max)(b.mass, p.mass * 0.18f);
                    p.mass = (std::max)(p.mass, b.mass * 0.5f);
                }
        for (const RagdollBody& b : out.bodies) out.mass += b.mass;
        const f32 heavier = mass > 0.0f ? mass / out.mass : 1.0f;
        out.mass *= heavier;
        for (RagdollBody& b : out.bodies)
        {
            b.mass *= heavier;
            const f32 r2 = b.radius * b.radius, l = b.halfLength * 2.0f + b.radius * 1.5f, across = b.mass * (3.0f * r2 + l * l) / 12.0f;
            b.inertia = { across, (std::max)(0.5f * b.mass * r2, across * 0.35f), across };  // thin limbs would spin like tops
        }
        for (usize i = 0; i < bones; ++i)
            for (i32 p = static_cast<i32>(i); p >= 0 && out.bodyOf[i] < 0; p = up(p))
                for (usize k = 0; k < out.bodies.size(); ++k) if (out.bodies[k].bone == p) out.bodyOf[i] = static_cast<i32>(k);

        // ---- how far joints go: what the clips do, what knees and elbows do anyway, and a little more ----
        std::vector<std::vector<Quat>> seen(out.bodies.size());
        const auto relative = [&](const Pose& pose, const RagdollBody& b) {
            const i32 stop = out.bodies[static_cast<usize>(b.parent)].bone;
            Quat q = Quat::identity();
            i32 p = b.bone;
            for (; p >= 0 && p != stop; p = up(p)) q = pose.rotations[static_cast<usize>(p)] * q;
            if (p == stop) return q.normalized();
            Quat other = Quat::identity();  // not above it: by way of the root
            for (p = stop; p >= 0; p = up(p)) other = pose.rotations[static_cast<usize>(p)] * other;
            return (other.conjugate() * q).normalized(); };
        Pose pose;
        pose.setRestPose(skel);
        for (usize i = 1; i < out.bodies.size(); ++i) seen[i].push_back(relative(pose, out.bodies[i]));
        for (const AnimClipAsset* c : clips)
            for (u32 k = 0; k < 12; ++k)
            {
                sampleClip(skel, *c, c->duration * static_cast<f32>(k) / 11.0f, pose);
                for (usize i = 1; i < out.bodies.size(); ++i) seen[i].push_back(relative(pose, out.bodies[i]));
            }
        for (usize i = 1; i < out.bodies.size(); ++i)
        {
            RagdollBody& b = out.bodies[i];
            std::vector<Quat>& all = seen[i];
            Vec3 least{ 20, 20, 15 };
            f32 more = 10.0f;
            const Limbs::Limb* hinge = nullptr;
            bool arm = false;
            for (i32 k = 0; k < 2; ++k)
                for (i32 leg = 0; leg < 2; ++leg)
                {
                    const Limbs::Limb& l = leg ? limbs.legs[k] : limbs.arms[k];
                    if (b.bone == l.upper) least = leg ? Vec3{ 55, 35, 25 } : Vec3{ 70, 60, 40 };
                    else if (b.bone == l.end) least = leg ? Vec3{ 30, 15, 12 } : Vec3{ 45, 30, 20 };
                    else if (b.bone == l.middle && l.whole()) { least = { 60, 6, 5 }; more = 5.0f; hinge = &l; arm = !leg; }
                }
            if (b.bone == limbs.head) least = { 35, 30, 25 };
            if (hinge && out.bodies[static_cast<usize>(b.parent)].bone == hinge->upper)
            {
                const Vec3 p0 = rest[static_cast<usize>(hinge->upper)].getTranslation(), p1 = rest[static_cast<usize>(hinge->middle)].getTranslation(), p2 = rest[static_cast<usize>(hinge->end)].getTranslation();
                const Vec3 first = (p1 - p0).normalized(), second = (p2 - p1).normalized(), way = arm ? limbs.facing : -limbs.facing;
                const Vec3 axis = Vec3::cross(second, way).normalized();
                const f32 bent = std::atan2(Vec3::dot(Vec3::cross(first, second), axis), Vec3::dot(first, second));
                const Quat parentRest = restTurn[static_cast<usize>(hinge->upper)], own = restTurn[static_cast<usize>(hinge->middle)];
                if (axis.lengthSq() > 0.5f)
                {
                    // Whatever a clip does with it, a knee stays a hinge; an elbow also lets the forearm twist.
                    const Quat base = (parentRest.conjugate() * own).normalized();
                    const Vec3 on = parentRest.conjugate().rotate(axis), along = parentRest.conjugate().rotate(second);
                    const f32 loose = 6.0f * kDegToRad, twist = arm ? 80.0f * kDegToRad : loose;
                    for (Quat& q : all)
                    {
                        const Vec3 v = logOf((q * base.conjugate()).normalized());
                        const f32 bend = std::clamp(Vec3::dot(v, on), -bent - loose, 150.0f * kDegToRad - bent), turn = std::clamp(Vec3::dot(v, along), -twist, twist);
                        Vec3 side = v - on * Vec3::dot(v, on) - along * Vec3::dot(v, along);
                        if (const f32 l = side.length(); l > loose) side = side * (loose / l);
                        q = (expOf(on * bend + along * turn + side) * base).normalized();
                    }
                }
                if (axis.lengthSq() > 0.5f)
                    for (const f32 deg : { 4.0f, 35.0f, 70.0f, 105.0f, 135.0f }) all.push_back((parentRest.conjugate() * Quat::fromAxisAngle(axis, deg * kDegToRad - bent) * own).normalized());
            }
            Quat sum{ 0, 0, 0, 0 };
            for (Quat& q : all)
            {
                if (q.x * all[0].x + q.y * all[0].y + q.z * all[0].z + q.w * all[0].w < 0.0f) q = { -q.x, -q.y, -q.z, -q.w };
                sum = { sum.x + q.x, sum.y + q.y, sum.z + q.z, sum.w + q.w };
            }
            b.middle = sum.normalized();
            std::vector<Vec3> turns;
            const auto measure = [&](Vec3& lo, Vec3& hi) {
                turns.clear();
                for (const Quat& q : all) turns.push_back(logOf(b.middle.conjugate() * q));
                lo = Vec3(1e9f); hi = Vec3(-1e9f);
                const Quat back = b.axes.conjugate();
                for (const Vec3& t : turns) { const Vec3 v = back.rotate(t); for (i32 a = 0; a < 3; ++a) { lo[a] = (std::min)(lo[a], v[a]); hi[a] = (std::max)(hi[a], v[a]); } } };
            Vec3 lo, hi;
            measure(lo, hi);
            b.axes = mainAxes(turns);
            measure(lo, hi);
            b.middle = (b.middle * expOf(b.axes.rotate((lo + hi) * 0.5f))).normalized();
            measure(lo, hi);
            for (i32 a = 0; a < 3; ++a) b.range[a] = std::clamp((std::max)((std::max)(-lo[a], hi[a]) + more * kDegToRad, least[a] * kDegToRad), 0.02f, 1.9f);
            if (rig)
                for (const RigJoint& j : rig->joints)
                    if (j.bone == skel.bones[static_cast<usize>(b.bone)].name) for (i32 a = 0; a < 3; ++a) if (j.range[a] >= 0.0f) b.range[a] = std::clamp(j.range[a] * kDegToRad, 0.005f, 2.6f);
        }

        // ---- who may not go through whom: those that are apart at rest and not neighbours ----
        const auto line = [&](const RagdollBody& b, Vec3& a, Vec3& d) {
            const Mat4& m = rest[static_cast<usize>(b.bone)];
            const Vec3 half = b.frame.rotate({ 0, b.halfLength, 0 });
            a = m.transformPoint(b.center - half);
            d = m.transformPoint(b.center + half) - a; };
        for (usize i = 0; i < out.bodies.size(); ++i)
            for (usize k = i + 1; k < out.bodies.size(); ++k)
            {
                const RagdollBody &a = out.bodies[i], &b = out.bodies[k];
                if (b.parent == static_cast<i32>(i) || (a.parent >= 0 && a.parent == b.parent)) continue;
                Vec3 p, d, q, e;
                line(a, p, d);
                line(b, q, e);
                f32 s = 0, t = 0;
                closestOnSegments(p, d, q, e, s, t);
                if ((p + d * s - q - e * t).length() > (a.radius + b.radius) * 0.9f) out.apart.push_back({ static_cast<u8>(i), static_cast<u8>(k) });
            }
        return out;
    }

    // =====================================================================================
    // The solver
    // =====================================================================================
    Vec3 RagdollSim::turnBy(const Part& p, const Vec3& v) { return p.q.rotate(p.q.conjugate().rotate(v) * p.invInertia); }
    f32 RagdollSim::lightness(const Part& p, const Vec3& r, const Vec3& n)
    {
        if (p.invMass <= 0.0f) return 0.0f;
        const Vec3 c = Vec3::cross(r, n);
        return p.invMass + Vec3::dot(c, turnBy(p, c));
    }
    void RagdollSim::spinBy(Part& p, const Vec3& d) { p.q = (Quat{ d.x * 0.5f, d.y * 0.5f, d.z * 0.5f, 1.0f } * p.q).normalized(); }
    void RagdollSim::applyAt(Part& p, const Vec3& r, const Vec3& push, f32 sign)
    {
        if (p.invMass <= 0.0f) return;
        p.x += push * (sign * p.invMass);
        spinBy(p, turnBy(p, Vec3::cross(r, push)) * sign);
    }
    // Turns the child by `turn` against its parent, each as much as it is light.
    bool RagdollSim::turnApart(Part* parent, Part& child, const Vec3& turn)
    {
        const f32 angle = turn.length();
        if (angle < 1e-7f) return false;
        const Vec3 n = turn / angle;
        const f32 wc = child.invMass > 0.0f ? Vec3::dot(n, turnBy(child, n)) : 0.0f, wp = parent && parent->invMass > 0.0f ? Vec3::dot(n, turnBy(*parent, n)) : 0.0f;
        if (wc + wp <= 1e-9f) return false;
        const Vec3 push = n * (angle / (wc + wp));
        if (wc > 0.0f) spinBy(child, turnBy(child, push));
        if (wp > 0.0f) spinBy(*parent, turnBy(*parent, push) * -1.0f);
        return true;
    }

    void RagdollSim::begin(const RagdollModel& model, f32 scale, std::span<const BonePlace> bones, std::span<const Vec3> velocity, std::span<const Vec3> spin)
    {
        m_model = &model;
        m_parts.assign(model.bodies.size(), {});
        for (usize i = 0; i < m_parts.size(); ++i)
        {
            Part& p = m_parts[i];
            const RagdollBody& b = model.bodies[i];
            const f32 cube = scale * scale * scale;
            p.mass     = b.mass * cube;
            p.inertia  = b.inertia * (cube * scale * scale);
            p.invMass  = 1.0f / p.mass;
            p.invInertia = { 1.0f / p.inertia.x, 1.0f / p.inertia.y, 1.0f / p.inertia.z };
            p.half     = b.halfLength * scale;
            p.radius   = b.radius * scale;
            p.toParentJoint = b.frame.conjugate().rotate(-b.center) * scale;
            p.q = (bones[i].turn * b.frame).normalized();
            p.x = bones[i].at + bones[i].turn.rotate(b.center) * scale;
            p.x0 = p.goalX = p.fromX = p.x;
            p.q0 = p.goalQ = p.fromQ = p.q;
            p.v = i < velocity.size() ? velocity[i] : Vec3{};
            p.w = i < spin.size() ? spin[i] : Vec3{};
        }
        for (usize i = 1; i < m_parts.size(); ++i) { join(i, bones); target(static_cast<u32>(i), relative(i)); }
        for (usize i = 1; i < m_parts.size(); ++i)
        {
            f32 all = 0.0f;
            for (usize k = i; k < m_parts.size(); ++k)
            {
                usize up = k;
                while (up > i) up = static_cast<usize>(model.bodies[up].parent);
                if (up == i) all += m_parts[k].mass * (m_parts[k].x - bones[i].at).lengthSq() + m_parts[k].inertia.x;
            }
            const f32 a = m_parts[i].inertia.x, b = m_parts[static_cast<usize>(model.bodies[i].parent)].inertia.x;
            m_parts[i].load = (std::max)(all * (a + b) / (a * b), 1.0f);
        }
    }
    // The joint is where the pose has it: clips also move bones a little, and there may be bones without a body in between.
    void RagdollSim::join(usize i, std::span<const BonePlace> bones)
    {
        const usize parent = static_cast<usize>(m_model->bodies[i].parent);
        const RagdollBody& o = m_model->bodies[parent];
        const f32 scale = o.radius > 0.0f ? m_parts[parent].radius / o.radius : 1.0f;
        m_parts[i].inParent = o.frame.conjugate().rotate(bones[parent].turn.conjugate().rotate(bones[i].at - bones[parent].at) - o.center * scale);
    }
    void RagdollSim::follow(std::span<const BonePlace> bones, const Quat& turned, f32 keep)
    {
        BonePlace now[kMostRagdollBodies];
        for (usize i = 0; i < m_parts.size(); ++i)
        {
            Part& p = m_parts[i];
            const RagdollBody& b = m_model->bodies[i];
            now[i] = bones[i];
            if (i > 0)
            {
                const usize parent = static_cast<usize>(b.parent);
                const Quat fresh = (bones[parent].turn.conjugate() * bones[i].turn).normalized();
                if (!p.held)
                {
                    const Vec3 off = logOf(relative(i) * p.target.conjugate()) * keep;
                    now[i].turn = (now[parent].turn * expOf(off) * fresh).normalized();
                }
                else now[i].turn = (now[parent].turn * fresh).normalized();
                now[i].at = now[parent].at + now[parent].turn.rotate(bones[parent].turn.conjugate().rotate(bones[i].at - bones[parent].at));
            }
        }
        for (usize i = 0; i < m_parts.size(); ++i)
        {
            Part& p = m_parts[i];
            const RagdollBody& b = m_model->bodies[i];
            const f32 scale = b.radius > 0.0f ? p.radius / b.radius : 1.0f;
            p.q = (now[i].turn * b.frame).normalized();
            p.x = now[i].at + now[i].turn.rotate(b.center) * scale;
            p.goalX = p.fromX = p.x0 = p.x;
            p.goalQ = p.fromQ = p.q0 = p.q;
            p.v = turned.rotate(p.v) * keep;
            p.w = turned.rotate(p.w) * keep;
            if (i > 0) { join(i, bones); target(static_cast<u32>(i), (bones[static_cast<usize>(b.parent)].turn.conjugate() * bones[i].turn).normalized()); }
        }
    }
    f32 RagdollSim::away() const
    {
        f32 most = 0;
        for (usize i = 1; i < m_parts.size(); ++i) if (!m_parts[i].held) most = (std::max)(most, logOf(relative(i) * m_parts[i].target.conjugate()).length());
        return most;
    }

    Quat RagdollSim::relative(usize i) const
    {
        const RagdollBody& b = m_model->bodies[i];
        const Part &c = m_parts[i], &p = m_parts[static_cast<usize>(b.parent)];
        return ((p.q * m_model->bodies[static_cast<usize>(b.parent)].frame.conjugate()).conjugate() * (c.q * b.frame.conjugate())).normalized();
    }

    void RagdollSim::holdStill(u32 body, bool on)
    {
        Part& p = m_parts[body];
        p.held       = on;
        p.invMass    = on ? 0.0f : 1.0f / p.mass;
        p.invInertia = on ? Vec3{} : Vec3{ 1.0f / p.inertia.x, 1.0f / p.inertia.y, 1.0f / p.inertia.z };
    }
    void RagdollSim::goal(u32 body, const BonePlace& bone)
    {
        Part& p = m_parts[body];
        const RagdollBody& b = m_model->bodies[body];
        const f32 scale = b.radius > 0.0f ? p.radius / b.radius : 1.0f;
        p.goalX = bone.at + bone.turn.rotate(b.center) * scale;
        p.goalQ = (bone.turn * b.frame).normalized();
    }
    void RagdollSim::target(u32 body, const Quat& inParent)
    {
        Part& p = m_parts[body];
        const RagdollBody& b = m_model->bodies[body];
        p.target = inParent;
        const Vec3 v = b.axes.conjugate().rotate(logOf(b.middle.conjugate() * inParent));
        for (i32 a = 0; a < 3; ++a) p.range[a] = (std::max)(b.range[a], std::abs(v[a]) + 0.01f);
    }
    void RagdollSim::push(u32 body, const Vec3& impulse, const Vec3& at)
    {
        Part& p = m_parts[body];
        // The lever is not longer than the limb, and nothing gets faster than a throw.
        Vec3 r = at - p.x;
        const f32 most = p.half + p.radius;
        if (r.length() > most) r = r.normalized() * most;
        // A blow takes time, and meanwhile the joints pass it on: what is more than one part takes goes to the whole body.
        constexpr f32 kAtOnce = 3.5f;  // m/s
        const f32 much = impulse.length() * p.invMass, share = much > kAtOnce ? kAtOnce / much : 1.0f;
        f32 loose = 0.0f;
        for (const Part& o : m_parts) if (o.invMass > 0.0f) loose += o.mass;
        if (share < 1.0f && loose > 0.0f) for (Part& o : m_parts) if (o.invMass > 0.0f) o.v += impulse * ((1.0f - share) / loose);
        p.v += impulse * (share * p.invMass);
        Vec3 spin = turnBy(p, Vec3::cross(r, impulse * share));
        if (spin.length() > 10.0f) spin = spin.normalized() * 10.0f;
        p.w += spin;
    }
    void RagdollSim::move(const Vec3& by) { for (Part& p : m_parts) { p.x += by; p.x0 += by; p.goalX += by; p.fromX += by; } }

    BonePlace RagdollSim::bone(u32 body) const
    {
        const Part& p = m_parts[body];
        BonePlace out;
        out.turn = (p.q * m_model->bodies[body].frame.conjugate()).normalized();
        out.at   = p.x + p.q.rotate(p.toParentJoint);
        return out;
    }
    f32 RagdollSim::reach(u32 body) const { return m_parts[body].half + m_parts[body].radius; }
    f32 RagdollSim::lowest() const
    {
        f32 y = 1e30f;
        for (const Part& p : m_parts) y = (std::min)(y, p.x.y - std::abs(p.q.rotate({ 0, p.half, 0 }).y) - p.radius);
        return y;
    }
    f32 RagdollSim::fastest() const { f32 v = 0; for (const Part& p : m_parts) v = (std::max)(v, p.v.length() + p.w.length() * (p.half + p.radius) * 0.5f); return v; }
    f32 RagdollSim::widestJoint(u32* which) const
    {
        f32 d = 0;
        for (usize i = 1; i < m_parts.size(); ++i)
        {
            const Part &c = m_parts[i], &p = m_parts[static_cast<usize>(m_model->bodies[i].parent)];
            if (const f32 l = (c.x + c.q.rotate(c.toParentJoint) - p.x - p.q.rotate(c.inParent)).length(); l > d) { d = l; if (which) *which = static_cast<u32>(i); }
        }
        return d;
    }
    f32 RagdollSim::overbent(u32* which) const
    {
        f32 most = 0;
        for (usize i = 1; i < m_parts.size(); ++i)
        {
            const RagdollBody& b = m_model->bodies[i];
            const Vec3 v = b.axes.conjugate().rotate(logOf(b.middle.conjugate() * relative(i)));
            for (i32 a = 0; a < 3; ++a) if (const f32 o = std::abs(v[a]) - m_parts[i].range[a]; o > most) { most = o; if (which) *which = static_cast<u32>(i); }
        }
        return most;
    }

    template <typename F>
    void RagdollSim::touch(const Part& p, const RagdollObstacle& o, F&& fn)
    {
        const Vec3 half = p.q.rotate({ 0, p.half, 0 }), a = p.x - half, d = half * 2.0f;
        if (o.kind == RagdollObstacle::Kind::Shape)
        {
            physics::Shape bone;
            bone.kind       = physics::Shape::Kind::Capsule;
            bone.center     = p.x - o.center;
            bone.axes[1]    = p.half > 1e-5f ? half / p.half : Vec3{ 0, 1, 0 };
            bone.radius     = p.radius;
            bone.halfHeight = p.half;
            bone.measure();
            physics::Manifold m[physics::kMostManifolds];
            const u32 n = physics::collide(bone, o.shape->shape, 0.0f, m);
            for (u32 i = 0; i < n; ++i)
                for (u32 k = 0; k < m[i].count; ++k)
                    if (m[i].gaps[k] < 0.0f)
                    {
                        const f32 s = p.half > 1e-5f ? std::clamp(Vec3::dot(m[i].points[k] - bone.center, bone.axes[1]), -p.half, p.half) : 0.0f;
                        fn(p.x + bone.axes[1] * s, m[i].normal, -m[i].gaps[k]);
                    }
            return;
        }
        if (o.kind != RagdollObstacle::Kind::Box)
        {
            const Vec3 tip = o.kind == RagdollObstacle::Kind::Capsule ? o.axes[1] * o.halfHeight : Vec3{};
            const auto at = [&](f32 s) {
                const Vec3 q = a + d * s;
                const f32 len2 = tip.lengthSq() * 4.0f, t = len2 > 1e-9f ? std::clamp(Vec3::dot(q - o.center + tip, tip * 2.0f) / len2, 0.0f, 1.0f) : 0.5f;
                const Vec3 c = o.center + tip * (2.0f * t - 1.0f), away = q - c;
                const f32 l = away.length(), depth = p.radius + o.radius - l;
                if (depth > 0.0f) fn(q, l > 1e-5f ? away / l : Vec3{ 0, 1, 0 }, depth); };
            f32 s = 0, t = 0;
            closestOnSegments(a, d, o.center - tip, tip * 2.0f, s, t);
            at(s);
            if (o.kind == RagdollObstacle::Kind::Capsule && p.half > p.radius * 0.5f) { if (s > 0.25f) at(0.0f); if (s < 0.75f) at(1.0f); }
            return;
        }
        // In the axes of the box
        const auto in = [&](const Vec3& v) { return Vec3{ Vec3::dot(v, o.axes[0]), Vec3::dot(v, o.axes[1]), Vec3::dot(v, o.axes[2]) }; };
        const Vec3 A = in(a - o.center), D = in(d);
        const auto at = [&](f32 s) {
            const Vec3 q = A + D * s;
            Vec3 c;
            bool inside = true;
            for (i32 i = 0; i < 3; ++i) { c[i] = std::clamp(q[i], -o.half[i], o.half[i]); inside &= c[i] == q[i]; }
            Vec3 n{};
            f32 depth = 0;
            if (!inside)
            {
                n = q - c;
                const f32 l = n.length();
                depth = p.radius - l;
                if (depth <= 0.0f) return;
                n = n / l;
            }
            else
            {
                i32 k = 0;
                f32 out = 1e30f;
                for (i32 i = 0; i < 3; ++i) if (const f32 e = o.half[i] - std::abs(q[i]); e < out) { out = e; k = i; }
                n[k] = q[k] >= 0.0f ? 1.0f : -1.0f;
                depth = out + p.radius;
            }
            fn(a + d * s, o.axes[0] * n.x + o.axes[1] * n.y + o.axes[2] * n.z, depth); };
        at(0.0f);
        if (p.half <= 1e-4f) return;
        at(1.0f);
        f32 s = 0.5f;  // where its side is nearest to an edge
        const f32 len2 = D.lengthSq();
        for (i32 k = 0; k < 6; ++k)
        {
            const Vec3 q = A + D * s;
            Vec3 c;
            for (i32 i = 0; i < 3; ++i) c[i] = std::clamp(q[i], -o.half[i], o.half[i]);
            s = std::clamp(Vec3::dot(c - A, D) / len2, 0.0f, 1.0f);
        }
        if (s > 0.05f && s < 0.95f) at(s);
    }

    f32 RagdollSim::deepest(std::span<const RagdollObstacle> obstacles, std::span<const RagdollGround> ground) const
    {
        f32 most = 0;
        for (usize i = 0; i < m_parts.size(); ++i)
        {
            const Part& p = m_parts[i];
            for (const RagdollObstacle& o : obstacles) touch(p, o, [&](const Vec3&, const Vec3&, f32 depth) { most = (std::max)(most, depth); });
            if (i < ground.size()) most = (std::max)(most, ground[i].height - (p.x.y - std::abs(p.q.rotate({ 0, p.half, 0 }).y) - p.radius));
        }
        return most;
    }

    void RagdollSim::step(f32 dt, const Settings& set, std::span<RagdollObstacle> obstacles, std::span<const RagdollGround> ground)
    {
        if (dt <= 0.0f || m_parts.empty()) return;
        const u32 steps = std::clamp(static_cast<u32>(std::ceil(dt * 480.0f - 0.01f)), 1u, 40u);
        const f32 h = dt / static_cast<f32>(steps), omega = 2.0f * kPi * set.tension, stiff = omega * h * omega * h;
        const f32 calm = 1.0f - std::exp(-(set.damping + 1.4f * omega) * h), air = std::exp(-(0.12f + set.drag) * h), slow = std::exp(-(0.6f + set.drag) * h);
        const usize count = m_parts.size();

        m_near.clear();
        if (set.contacts)
            for (u32 i = 0; i < count; ++i)
            {
                const Part& p = m_parts[i];
                const f32 r = p.half + p.radius + (p.v.length() + 10.0f * dt) * dt + 0.05f;
                for (u32 k = 0; k < obstacles.size(); ++k)
                {
                    const RagdollObstacle& o = obstacles[k];
                    const f32 bound = (o.kind == RagdollObstacle::Kind::Box ? o.half.length() : o.radius + o.halfHeight) + o.velocity.length() * dt;
                    if ((o.center - p.x).lengthSq() < (r + bound) * (r + bound)) m_near.push_back({ i, k });
                }
            }
        for (Part& p : m_parts) { p.fromX = p.x; p.fromQ = p.q; }
        m_pairs.clear();
        if (set.contacts)
            for (const auto& [i, k] : m_model->apart)
            {
                const Part &a = m_parts[i], &b = m_parts[k];
                const f32 reach = a.half + a.radius + b.half + b.radius + (a.v - b.v).length() * dt + 0.02f;
                if ((a.x - b.x).lengthSq() < reach * reach) m_pairs.push_back({ i, k });
            }

        for (u32 n = 0; n < steps; ++n)
        {
            for (Part& p : m_parts)
            {
                p.x0 = p.x;
                p.q0 = p.q;
                if (p.held)
                {
                    const f32 t = static_cast<f32>(n + 1) / static_cast<f32>(steps);
                    p.x = Vec3::lerp(p.fromX, p.goalX, t);
                    p.q = Quat::slerp(p.fromQ, p.goalQ, t);
                    continue;
                }
                p.v = (p.v + set.gravity * h) * air;
                p.w = p.w * slow;
                p.x += p.v * h;
                spinBy(p, p.w * h);
            }
            // ---- joints: where, how far, and what the muscles want ----
            const auto solveJoints = [&](bool muscles) {
            for (usize i = 1; i < count; ++i)
            {
                Part& c = m_parts[i];
                const RagdollBody& b = m_model->bodies[i];
                Part& p = m_parts[static_cast<usize>(b.parent)];
                if (c.held && p.held) continue;
                const Quat parentBone = p.q * m_model->bodies[static_cast<usize>(b.parent)].frame.conjugate();
                if (muscles && stiff > 0.0f)
                {
                    const f32 pull = stiff * c.load / (1.0f + stiff * c.load);
                    const Vec3 turn = parentBone.rotate(logOf(c.target * relative(i).conjugate()));
                    turnApart(&p, c, turn * pull);
                }
                const Quat frame = p.q * m_model->bodies[static_cast<usize>(b.parent)].frame.conjugate() * b.middle * b.axes;
                const Quat now   = (b.axes.conjugate() * b.middle.conjugate() * relative(i) * b.axes).normalized();
                const Vec3 v = logOf(now), in{ std::clamp(v.x, -c.range.x, c.range.x), std::clamp(v.y, -c.range.y, c.range.y), std::clamp(v.z, -c.range.z, c.range.z) };
                if (!(v == in)) turnApart(&p, c, frame.rotate(logOf(expOf(in) * now.conjugate())));

                const Vec3 rc = c.q.rotate(c.toParentJoint), rp = p.q.rotate(c.inParent), gap = c.x + rc - p.x - rp;
                const f32 l = gap.length();
                if (l < 1e-7f) continue;
                const Vec3 dir = gap / l;
                const f32 w = lightness(c, rc, dir) + lightness(p, rp, dir);
                if (w <= 0.0f) continue;
                const Vec3 push = dir * (l / w);
                applyAt(c, rc, push, -1.0f);
                applyAt(p, rp, push, 1.0f);
            } };
            solveJoints(true);
            // ---- contacts ----
            m_contacts.clear();
            if (set.contacts)
            {
                const auto meet = [&](u32 i, const Vec3& onAxis, const Vec3& normal, f32 depth, const Vec3& surface, i32 obstacle, f32 hard) {
                    Part& p = m_parts[i];
                    if (p.invMass <= 0.0f) return;
                    const Vec3 r = onAxis - normal * p.radius - p.x, was = p.x0 + p.q0.rotate(p.q.conjugate().rotate(r)), moved = p.x + r - was - surface * h;
                    // What went in during this step comes out at once, what was in before slowly, so nothing is shot away.
                    const f32 before = (std::max)(depth + Vec3::dot(moved, normal), 0.0f), out = (std::max)(depth - before * 0.85f, 0.0f) * hard;
                    if (out <= 0.0f) return;
                    const f32 w = lightness(p, r, normal), much = out / w;
                    Contact c{ i, p.q.conjugate().rotate(r), normal, surface, much, Vec3::dot(p.v + Vec3::cross(p.w, r) - surface, normal), obstacle };
                    applyAt(p, r, normal * much, 1.0f);
                    const Vec3 slid = moved - normal * Vec3::dot(moved, normal);
                    if (const f32 l = slid.length(); l > 1e-7f)
                    {
                        const Vec3 dir = slid / l;
                        const f32 stop = l / lightness(p, r, dir);
                        if (stop < set.friction * much) applyAt(p, r, dir * stop, -1.0f);
                    }
                    m_contacts.push_back(c); };
                for (u32 i = 0; i < count && i < ground.size(); ++i)
                {
                    const Part& p = m_parts[i];
                    const RagdollGround& g = ground[i];
                    if (p.x.y - p.half - p.radius > g.height + 0.5f) continue;
                    const Vec3 base{ p.fromX.x, g.height, p.fromX.z };
                    for (const f32 s : { -1.0f, 1.0f })
                    {
                        const Vec3 q = m_parts[i].x + m_parts[i].q.rotate({ 0, m_parts[i].half * s, 0 });
                        const f32 depth = p.radius - Vec3::dot(q - base, g.normal);
                        if (depth > 0.0f) meet(i, q, g.normal, depth, {}, -1, 1.0f);
                    }
                }
                for (const auto& [i, k] : m_near)
                {
                    RagdollObstacle o = obstacles[k];
                    o.center += o.velocity * (h * static_cast<f32>(n + 1));
                    struct Hit { Vec3 at, normal; f32 depth; } hits[3];
                    u32 found = 0;
                    touch(m_parts[i], o, [&](const Vec3& at, const Vec3& normal, f32 depth) { if (found < 3) hits[found++] = { at, normal, depth }; });
                    for (u32 j = 0; j < found; ++j) meet(i, hits[j].at, hits[j].normal, hits[j].depth, o.velocity, static_cast<i32>(k), o.soft ? 0.25f : 1.0f);
                }
                for (const auto& [i, k] : m_pairs)
                {
                    Part &a = m_parts[i], &b = m_parts[k];
                    const f32 reach = a.half + a.radius + b.half + b.radius;
                    if ((a.x - b.x).lengthSq() > reach * reach) continue;
                    const Vec3 ha = a.q.rotate({ 0, a.half, 0 }), hb = b.q.rotate({ 0, b.half, 0 });
                    f32 s = 0, t = 0;
                    closestOnSegments(a.x - ha, ha * 2.0f, b.x - hb, hb * 2.0f, s, t);
                    const Vec3 pa = a.x + ha * (2.0f * s - 1.0f), pb = b.x + hb * (2.0f * t - 1.0f), d = pa - pb;
                    const f32 l = d.length(), depth = (a.radius + b.radius) * 0.9f - l;
                    if (depth <= 0.0f || l < 1e-5f) continue;
                    const Vec3 dir = d / l, ra = pa - a.x, rb = pb - b.x;
                    const f32 w = lightness(a, ra, dir) + lightness(b, rb, dir);
                    if (w <= 0.0f) continue;
                    const Vec3 push = dir * (depth * 0.3f / w);
                    applyAt(a, ra, push, 1.0f);
                    applyAt(b, rb, push, -1.0f);
                }
            }
            if (!m_contacts.empty()) solveJoints(false);
            // ---- speeds are what really happened ----
            for (Part& p : m_parts)
            {
                p.v = (p.x - p.x0) / h;
                p.w = logOf(p.q * p.q0.conjugate()) / h;
                // A light tail would crack like a whip.
                if (const f32 l = p.w.length(); l > 25.0f) p.w = p.w * (25.0f / l);
                if (const f32 l = p.v.length(); l > 40.0f) p.v = p.v * (40.0f / l);
            }
            for (usize i = 1; i < count; ++i)
            {
                Part& c = m_parts[i];
                Part& p = m_parts[static_cast<usize>(m_model->bodies[i].parent)];
                const Vec3 d = c.w - p.w;
                const f32 l = d.length();
                if (l < 1e-5f || (c.held && p.held)) continue;
                const Vec3 dir = d / l;
                const f32 wc = Vec3::dot(dir, turnBy(c, dir)), wp = Vec3::dot(dir, turnBy(p, dir));
                if (wc + wp <= 1e-9f) continue;
                const Vec3 push = dir * (l * calm / (wc + wp));
                c.w -= turnBy(c, push);
                p.w += turnBy(p, push);
            }
            for (const Contact& c : m_contacts)
            {
                Part& p = m_parts[c.part];
                const Vec3 r = p.q.rotate(c.r), v = p.v + Vec3::cross(p.w, r) - c.surface;
                const f32 along = Vec3::dot(v, c.normal), bounce = c.before < -1.5f ? -0.08f * c.before : 0.0f;
                const Vec3 across = v - c.normal * along;
                const f32 l = across.length();
                Vec3 change = along > bounce ? c.normal * (bounce - along) : Vec3{};
                if (l > 1e-5f) change -= across * ((std::min)(set.friction * c.impulse / h * lightness(p, r, across / l), l) / l);
                const f32 much = change.length();
                if (much > 1e-6f)
                {
                    const Vec3 dir = change / much, push = dir * (much / lightness(p, r, dir));
                    p.v += push * p.invMass;
                    p.w += turnBy(p, Vec3::cross(r, push));
                }
                if (c.obstacle < 0) continue;
                RagdollObstacle& o = obstacles[static_cast<usize>(c.obstacle)];
                if (!o.moves) continue;
                const f32 back = c.impulse / h;
                o.push   -= c.normal * back;
                o.pushAt += (p.x + r) * back;
                o.pushed += back;
            }
        }
    }
}
