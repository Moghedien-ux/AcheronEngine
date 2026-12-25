#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/Retarget.h>
#include <Acheron/Content/Rig.h>
#include <Acheron/World/Combat.h>
#include <algorithm>
#include <cmath>

namespace acheron::anim
{
    using content::AnimClipAsset;
    using content::BoneTrack;
    using content::SkeletonAsset;

    namespace
    {
        // ---- turns as vectors ---------------------------------------------------------------------------------------
        Vec3 logOf(Quat q)
        {
            q = q.normalized();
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
            return Quat{ v.x * s, v.y * s, v.z * s, std::cos(a * 0.5f) }.normalized();
        }

        // ---- the step from one key to the next, and speeds, for each kind of value --------------------------------
        f32  stepOf(f32 a, f32 b) { return b - a; }
        Vec3 stepOf(const Vec3& a, const Vec3& b) { return b - a; }
        Vec3 stepOf(const Quat& a, const Quat& b) { return logOf(a.conjugate() * b); }  // the same vector seen from either end

        // Fritsch & Carlson 1980 / Fritsch & Butland 1984: no speed at a turning point, never faster than the neighbours allow.
        f32 speedAt(f32 before, f32 after, f32 h0, f32 h1)
        {
            if (before * after <= 0.0f) return 0.0f;
            const f32 w0 = 2.0f * h1 + h0, w1 = h1 + 2.0f * h0;
            return (w0 + w1) / (w0 / before + w1 / after);
        }
        Vec3 speedAt(const Vec3& a, const Vec3& b, f32 h0, f32 h1) { return { speedAt(a.x, b.x, h0, h1), speedAt(a.y, b.y, h0, h1), speedAt(a.z, b.z, h0, h1) }; }

        template <typename T> T hermite(const T& a, const T& b, const T& out, const T& in, f32 h, f32 u)
        {
            const f32 u2 = u * u, u3 = u2 * u;
            return a * (2.0f * u3 - 3.0f * u2 + 1.0f) + out * (h * (u3 - 2.0f * u2 + u)) + b * (3.0f * u2 - 2.0f * u3) + in * (h * (u3 - u2));
        }
        f32  between(f32 a, f32 b, f32 out, f32 in, f32 h, f32 u) { return hermite(a, b, out, in, h, u); }
        Vec3 between(const Vec3& a, const Vec3& b, const Vec3& out, const Vec3& in, f32 h, f32 u) { return hermite(a, b, out, in, h, u); }
        Quat between(const Quat& a, const Quat& b, const Vec3& out, const Vec3& in, f32 h, f32 u)  // a Bezier curve on the sphere (Shoemake 1985)
        {
            const Quat p1 = a * expOf(out * (h / 3.0f)), p2 = b * expOf(in * (-h / 3.0f));
            const Quat q0 = Quat::slerp(a, p1, u), q1 = Quat::slerp(p1, p2, u), q2 = Quat::slerp(p2, b, u);
            return Quat::slerp(Quat::slerp(q0, q1, u), Quat::slerp(q1, q2, u), u).normalized();
        }

        template <typename T> T at(const ClipSource::Keys<T>& keys, f32 x, const ClipSource& clip, const T& without)
        {
            const i32 n = static_cast<i32>(keys.size());
            if (n == 0) return without;
            if (n == 1) return keys[0].value;
            const bool around = clip.looping && clip.frames > 0 && keys.back().frame < clip.frames;  // the last key goes on to the first one
            const f32 period = static_cast<f32>(clip.frames);
            if (around) { x = std::fmod(x, period); if (x < 0.0f) x += period; }
            const auto frameOf = [&](i32 i) { return static_cast<f32>(keys[static_cast<usize>((i + n) % n)].frame) + (i < 0 ? -period : i >= n ? period : 0.0f); };
            const auto keyOf   = [&](i32 i) -> const auto& { return keys[static_cast<usize>((i + n) % n)]; };
            const auto there   = [&](i32 i) { return around || (i >= 0 && i < n); };

            i32 i = static_cast<i32>(std::upper_bound(keys.begin(), keys.end(), x, [](f32 v, const auto& k) { return v < static_cast<f32>(k.frame); }) - keys.begin()) - 1;
            if (!there(i)) return keys[0].value;
            if (!there(i + 1)) return keys.back().value;
            const auto& a = keyOf(i);
            const auto& b = keyOf(i + 1);
            const f32 h = frameOf(i + 1) - frameOf(i), u = (x - frameOf(i)) / h;
            if (a.ease == KeyEase::Hold || u <= 0.0f) return a.value;
            const auto straight = stepOf(a.value, b.value) * (1.0f / h);
            using Speed = std::remove_const_t<decltype(straight)>;
            Speed out = straight, in = straight;
            if (a.ease == KeyEase::Flat) out = Speed{};
            else if (a.ease == KeyEase::Smooth && there(i - 1) && keyOf(i - 1).ease != KeyEase::Hold)
            {
                const f32 h0 = frameOf(i) - frameOf(i - 1);
                out = speedAt(stepOf(keyOf(i - 1).value, a.value) * (1.0f / h0), straight, h0, h);
            }
            if (b.ease == KeyEase::Flat) in = Speed{};
            else if (b.ease == KeyEase::Smooth && there(i + 2))
            {
                const f32 h1 = frameOf(i + 2) - frameOf(i + 1);
                in = speedAt(straight, stepOf(b.value, keyOf(i + 2).value) * (1.0f / h1), h, h1);
            }
            return between(a.value, b.value, out, in, h, u);
        }

        // ---- one key per frame, in order ------------------------------------------------------------------------------
        template <typename T> void setKey(ClipSource::Keys<T>& keys, const ClipSource::Key<T>& k)
        {
            const auto it = std::lower_bound(keys.begin(), keys.end(), k.frame, [](const auto& a, i32 f) { return a.frame < f; });
            if (it != keys.end() && it->frame == k.frame) *it = k; else keys.insert(it, k);
        }
        // A new key in the middle is smooth; the first and last frame of something that happens once start and end at rest.
        KeyEase newEase(const ClipSource& c, i32 frame) { return !c.looping && (frame <= 0 || frame >= c.frames) ? KeyEase::Flat : KeyEase::Smooth; }
        template <typename T> KeyEase easeAt(const ClipSource::Keys<T>& keys, i32 frame, KeyEase otherwise)
        {
            for (const auto& k : keys) if (k.frame == frame) return k.ease;
            return otherwise;
        }

        ClipSource::Bone& boneRow(ClipSource& c, const std::string& name)
        {
            for (auto& b : c.bones) if (b.name == name) return b;
            return c.bones.emplace_back(ClipSource::Bone{ name, {}, {}, {} });
        }
        ClipSource::Number& numberRow(std::vector<ClipSource::Number>& rows, const std::string& name)
        {
            for (auto& r : rows) if (r.name == name) return r;
            return rows.emplace_back(ClipSource::Number{ name, {} });
        }
        void dropEmptyRows(ClipSource& c)
        {
            std::erase_if(c.bones, [](const auto& b) { return b.positions.empty() && b.rotations.empty() && b.scales.empty(); });
            std::erase_if(c.morphs, [](const auto& r) { return r.keys.empty(); });
            std::erase_if(c.curves, [](const auto& r) { return r.keys.empty(); });
            std::erase_if(c.handles, [](const auto& h) { return h.places.empty(); });
        }
        void sortEvents(ClipSource& c) { std::stable_sort(c.events.begin(), c.events.end(), [](const auto& a, const auto& b) { return a.frame < b.frame; }); }

        // fn(kind, row name, keys) for every list of keys; bones have up to three with one name.
        template <typename C, typename F> void eachList(C& c, F&& fn)
        {
            for (auto& b : c.bones) { fn(RowKind::Bone, b.name, b.positions); fn(RowKind::Bone, b.name, b.rotations); fn(RowKind::Bone, b.name, b.scales); }
            for (auto& r : c.morphs) fn(RowKind::Morph, r.name, r.keys);
            for (auto& r : c.curves) fn(RowKind::Curve, r.name, r.keys);
            for (auto& h : c.handles) { fn(RowKind::Handle, h.name, h.hold); fn(RowKind::Handle, h.name, h.places); fn(RowKind::Handle, h.name, h.turns); fn(RowKind::Handle, h.name, h.bends); }
        }

        // ---- fewest keys that keep to a dense track -----------------------------------------------------------------
        template <typename T, typename Off> ClipSource::Keys<T> fewest(const std::vector<T>& dense, const ClipSource& clip, f32 tolerance, Off&& off)
        {
            ClipSource::Keys<T> keys;
            const i32 last = static_cast<i32>(dense.size()) - 1;
            keys.push_back({ 0, dense[0], KeyEase::Smooth });
            if (!clip.looping || off(dense[0], dense[static_cast<usize>(last)]) > tolerance) keys.push_back({ last, dense[static_cast<usize>(last)], KeyEase::Smooth });
            for (i32 round = 0; round < 64; ++round)
            {
                std::vector<i32> more;  // the worst frame between every two keys
                for (usize k = 0; k < keys.size(); ++k)
                {
                    const i32 to = k + 1 < keys.size() ? keys[k + 1].frame : last + 1;
                    f32 worst = tolerance;
                    i32 where = -1;
                    for (i32 f = keys[k].frame + 1; f < to; ++f)
                        if (const f32 e = off(at(keys, static_cast<f32>(f), clip, dense[0]), dense[static_cast<usize>(f)]); e > worst) { worst = e; where = f; }
                    if (where >= 0) more.push_back(where);
                }
                if (more.empty()) break;
                for (const i32 f : more) setKey(keys, { f, dense[static_cast<usize>(f)], KeyEase::Smooth });
            }
            return keys;
        }

        std::vector<Mat4> modelOf(const SkeletonAsset& s, const Pose& p) { std::vector<Mat4> m; computeModelMatrices(s, p, m); return m; }
        Quat turnOf(const Mat4& m) { return world::rotationOf(m); }
        Quat turnFromTo(const Vec3& from, const Vec3& to)
        {
            const Vec3 a = from.normalized(), b = to.normalized();
            const f32 d = Vec3::dot(a, b);
            if (d < -0.9999f) return Quat::fromAxisAngle(Vec3::cross(a, std::abs(a.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }), kPi);
            const Vec3 c = Vec3::cross(a, b);
            return Quat{ c.x, c.y, c.z, 1.0f + d }.normalized();
        }
        void setModelTurn(const SkeletonAsset& s, const std::vector<Mat4>& model, Pose& pose, i32 bone, const Quat& turn)
        {
            const i32 p = s.bones[static_cast<usize>(bone)].parentIndex;
            pose.rotations[static_cast<usize>(bone)] = ((p >= 0 ? turnOf(model[static_cast<usize>(p)]).conjugate() : Quat::identity()) * turn).normalized();
        }
        bool above(const SkeletonAsset& s, i32 bone, i32 below) { for (i32 b = below; b >= 0; b = s.bones[static_cast<usize>(b)].parentIndex) if (b == bone) return true; return false; }

        // Bends a limb so that its end is at a place, turned as it was.
        void bendLimb(const SkeletonAsset& s, Pose& pose, const Limbs::Limb& l, const Vec3& to, const Quat& endTurn, const Vec3& straightBend, f32 swing = 0.0f)
        {
            const Vec3 a = boneModelMatrix(s, pose, l.upper).getTranslation(), b = boneModelMatrix(s, pose, l.middle).getTranslation(), c = boneModelMatrix(s, pose, l.end).getTranslation();
            const Vec3 line = (c - a).normalized();
            Vec3 bend = (b - a) - line * Vec3::dot(b - a, line);
            // A stretched limb does not say where its elbow goes.
            const f32 sure = std::clamp((bend.length() / (std::max)((b - a).length(), 1e-4f) - 0.02f) / 0.08f, 0.0f, 1.0f);
            bend = (bend.lengthSq() > 1e-10f ? bend.normalized() * sure : Vec3{}) + straightBend * (1.0f - sure);
            if (const Vec3 aim = (to - a).normalized(); swing != 0.0f) bend = Quat::fromAxisAngle(aim, swing * kPi / 180.0f).rotate(bend - aim * Vec3::dot(bend, aim));
            (void)solveTwoBoneIK(s, pose, l.upper, l.middle, l.end, to, a + bend.normalized() * (c - a).length() + (to - a) * 0.5f, 1.0f);
            pose.rotations[static_cast<usize>(l.end)] = (turnOf(boneModelMatrix(s, pose, s.bones[static_cast<usize>(l.end)].parentIndex)).conjugate() * endTurn).normalized();
        }

        struct Pins { bool on{ false }; Vec3 at[2]{}; Quat turn[2]{}; };
        Pins pinFeet(const SkeletonAsset& s, const Limbs& limbs, const Pose& pose, i32 moved, bool wanted)
        {
            Pins p;
            if (!wanted) return p;
            const std::vector<Mat4> m = modelOf(s, pose);
            for (i32 k = 0; k < 2; ++k)
            {
                const Limbs::Limb& l = limbs.legs[k];
                if (!l.whole() || moved == l.upper || !above(s, moved, l.upper)) continue;
                p.on = true;
                p.at[k] = m[static_cast<usize>(l.end)].getTranslation();
                p.turn[k] = turnOf(m[static_cast<usize>(l.end)]);
            }
            return p;
        }
        void holdFeet(const SkeletonAsset& s, const Limbs& limbs, Pose& pose, const Pins& p)
        {
            if (p.on) for (i32 k = 0; k < 2; ++k) if (limbs.legs[k].whole()) bendLimb(s, pose, limbs.legs[k], p.at[k], p.turn[k], limbs.facing);
        }

        // ---- the place of a handle ------------------------------------------------------------------------------------
        struct Place { Vec3 at{}; Quat turn{ Quat::identity() }; };
        Place spaceOf(const SkeletonAsset& s, const std::string& follows, const std::vector<Mat4>& model)
        {
            const i32 b = follows.empty() || follows[0] == '#' ? -1 : s.findBone(follows);
            return b >= 0 ? Place{ model[static_cast<usize>(b)].getTranslation(), turnOf(model[static_cast<usize>(b)]) } : Place{};
        }
        bool onGround(const ClipSource& c, const ClipSource::Handle& h) { return h.follows == kFollowsGround && c.rootMotion && c.travel.lengthSq() > 1e-10f; }
        // The ground goes back below the character by its travel. The keys of the round before and after are where they are on the ground then.
        Vec3 groundAt(const ClipSource::Keys<Vec3>& keys, f32 frame, const ClipSource& c)
        {
            ClipSource once;
            once.frames  = c.frames;
            once.looping = false;
            const f32 n = static_cast<f32>((std::max)(c.frames, 1));
            if (!c.looping || keys.empty() || keys.back().frame >= c.frames) return at(keys, frame, once, Vec3{}) - c.travel * (frame / n);
            ClipSource::Keys<Vec3> all;
            all.reserve(keys.size() * 3);
            for (i32 round = -1; round <= 1; ++round) for (const auto& k : keys) all.push_back({ k.frame + round * c.frames, k.value + c.travel * static_cast<f32>(round), k.ease });
            return at(all, frame, once, Vec3{}) - c.travel * (frame / n);
        }
        Place handleAt(const SkeletonAsset& s, const ClipSource& c, const ClipSource::Handle& h, f32 frame, const std::vector<Mat4>& model)
        {
            const Place in = spaceOf(s, h.follows, model);
            const Vec3 p = onGround(c, h) ? groundAt(h.places, frame, c) : at(h.places, frame, c, Vec3{});
            return { in.at + in.turn.rotate(p), (in.turn * at(h.turns, frame, c, Quat::identity())).normalized() };
        }
        void setHandle(ClipSource& c, const SkeletonAsset& s, ClipSource::Handle& h, i32 frame, const Place& now, const std::vector<Mat4>& model)
        {
            const Place in = spaceOf(s, h.follows, model);
            Vec3 p = in.turn.conjugate().rotate(now.at - in.at);
            if (onGround(c, h)) p += c.travel * (static_cast<f32>(frame) / static_cast<f32>((std::max)(c.frames, 1)));
            const KeyEase fresh = newEase(c, frame);
            setKey(h.places, { frame, p, easeAt(h.places, frame, fresh) });
            setKey(h.turns, { frame, (in.turn.conjugate() * now.turn).normalized(), easeAt(h.turns, frame, fresh) });
        }
        ClipSource::Handle* findHandle(ClipSource& c, const std::string& bone) { for (auto& h : c.handles) if (h.name == bone) return &h; return nullptr; }
        // Does this bone move when that handle does?
        bool movedBy(const SkeletonAsset& s, const ClipSource::Handle& h, i32 bone) { const i32 u = s.findBone(h.upper); return u >= 0 && bone >= 0 && above(s, u, bone); }
    }

    // ---- what a source says -------------------------------------------------------------------------------------------
    f32  valueAt(const ClipSource::Keys<f32>& k, f32 f, const ClipSource& c, f32 without) { return at(k, f, c, without); }
    Vec3 valueAt(const ClipSource::Keys<Vec3>& k, f32 f, const ClipSource& c, const Vec3& without) { return at(k, f, c, without); }
    Quat valueAt(const ClipSource::Keys<Quat>& k, f32 f, const ClipSource& c, const Quat& without) { return at(k, f, c, without); }

    void sampleSource(const SkeletonAsset& skel, const ClipSource& clip, f32 frame, Pose& out)
    {
        out.setRestPose(skel);
        for (const ClipSource::Bone& b : clip.bones)
        {
            const i32 i = skel.findBone(b.name);
            if (i < 0) continue;
            const usize k = static_cast<usize>(i);
            out.positions[k] = at(b.positions, frame, clip, out.positions[k]);
            out.rotations[k] = at(b.rotations, frame, clip, out.rotations[k]);
            out.scales[k]    = at(b.scales, frame, clip, out.scales[k]);
        }
        for (const auto& r : clip.morphs) out.morphs.emplace_back(content::morphHash(r.name), at(r.keys, frame, clip, 0.0f));
        for (const auto& r : clip.curves) out.curves.emplace_back(content::morphHash(r.name), at(r.keys, frame, clip, 0.0f));
        applyHandles(skel, clip, frame, out);
    }

    i32 rootOf(const SkeletonAsset& skel, const ClipSource& clip)
    {
        if (const i32 b = clip.rootBone.empty() ? -1 : skel.findBone(clip.rootBone); b >= 0) return b;
        return skel.bones.empty() ? -1 : 0;
    }

    void bakeSource(const SkeletonAsset& skel, ClipSource source, AnimClipAsset& clip)
    {
        source.frames = (std::max)(source.frames, 1);
        source.rate   = (std::max)(source.rate, 1.0f);
        const i32 n = source.frames;
        const auto timeOf = [&](i32 f) { return static_cast<f32>(f) / source.rate; };
        clip.duration   = timeOf(n);
        clip.frameRate  = source.rate;
        clip.looping    = source.looping;
        clip.rootMotion = source.rootMotion;
        clip.rootBone   = source.rootBone;
        clip.compressed = {};
        clip.tracks.clear();
        clip.morphs.clear();
        clip.curves.clear();
        clip.events.clear();

        const i32 root = rootOf(skel, source);
        const bool travels = source.rootMotion && source.travel.lengthSq() > 1e-10f && root >= 0;
        Vec3 travel = source.travel;
        if (travels)
            if (const i32 p = skel.bones[static_cast<usize>(root)].parentIndex; p >= 0)  // into the space its keys are in
            {
                Pose rest;
                rest.setRestPose(skel);
                travel = modelOf(skel, rest)[static_cast<usize>(p)].inverse().transformVector(travel);
            }
        if (travels) (void)boneRow(source, skel.bones[static_cast<usize>(root)].name);
        for (const ClipSource::Bone& b : source.bones)
        {
            BoneTrack t;
            t.boneName  = b.name;
            t.boneIndex = skel.findBone(b.name);
            const bool goes = travels && t.boneIndex == root;
            const Vec3 rest = t.boneIndex >= 0 ? skel.bones[static_cast<usize>(t.boneIndex)].restPosition : Vec3{};
            for (i32 f = 0; f <= n; ++f)
            {
                const f32 x = static_cast<f32>(f);
                if (goes || b.positions.size() > (f ? 1u : 0u)) t.positions.push_back({ timeOf(f), at(b.positions, x, source, rest) + (goes ? travel * (x / static_cast<f32>(n)) : Vec3{}) });
                if (b.rotations.size() > (f ? 1u : 0u)) t.rotations.push_back({ timeOf(f), at(b.rotations, x, source, Quat::identity()) });
                if (b.scales.size() > (f ? 1u : 0u)) t.scales.push_back({ timeOf(f), at(b.scales, x, source, Vec3{ 1, 1, 1 }) });
            }
            clip.tracks.push_back(std::move(t));
        }
        std::vector<i32> held;  // the bones of held limbs say in every frame what the handles make of them
        for (const auto& h : source.handles)
            if (h.hold.empty() || std::any_of(h.hold.begin(), h.hold.end(), [](const auto& k) { return k.value > 0.0f; }))
                for (const std::string* name : { &h.upper, &h.middle, &h.name }) if (const i32 b = skel.findBone(*name); b >= 0) held.push_back(b);
        if (!held.empty())
        {
            std::vector<BoneTrack*> to;
            clip.tracks.reserve(clip.tracks.size() + held.size());
            for (const i32 b : held)
            {
                auto t = std::find_if(clip.tracks.begin(), clip.tracks.end(), [&](const BoneTrack& x) { return x.boneIndex == b; });
                if (t == clip.tracks.end()) { clip.tracks.emplace_back(); t = clip.tracks.end() - 1; t->boneName = skel.bones[static_cast<usize>(b)].name; t->boneIndex = b; }
                t->rotations.clear();
                to.push_back(&*t);
            }
            Pose pose;
            for (i32 f = 0; f <= n; ++f)
            {
                sampleSource(skel, source, static_cast<f32>(f), pose);
                for (usize i = 0; i < held.size(); ++i) to[i]->rotations.push_back({ timeOf(f), pose.rotations[static_cast<usize>(held[i])] });
            }
        }
        const auto numbers = [&](const std::vector<ClipSource::Number>& rows, auto& out) {
            for (const auto& r : rows)
            {
                auto& to = out.emplace_back();
                to.name = r.name;
                to.hash = content::morphHash(r.name);
                for (i32 f = 0; f <= (r.keys.size() > 1 ? n : 0); ++f) to.keys.push_back({ timeOf(f), at(r.keys, static_cast<f32>(f), source, 0.0f) });
            }
        };
        numbers(source.morphs, clip.morphs);
        numbers(source.curves, clip.curves);
        for (const auto& e : source.events) clip.events.push_back({ timeOf(std::clamp(e.frame, 0, n)), e.name, e.value });
        clip.source = std::make_shared<const ClipSource>(std::move(source));
        ++clip.revision;
        noteProperties(clip);
    }

    ClipSource openClip(const SkeletonAsset& skel, const AnimClipAsset& clip, f32 tolerance, OpenReport* report)
    {
        if (clip.source) return *clip.source;
        ClipSource out;
        out.looping    = clip.looping;
        out.rootMotion = clip.rootMotion;
        out.rootBone   = clip.rootBone;
        out.rate       = clip.frameRate > 1.0f ? clip.frameRate : 30.0f;
        out.frames     = (std::max)(1, static_cast<i32>(std::lround(clip.duration * out.rate)));
        if (std::abs(static_cast<f32>(out.frames) / out.rate - clip.duration) > 1e-3f) out.rate = static_cast<f32>(out.frames) / (std::max)(clip.duration, 1e-3f);  // its length matters more
        const usize bones = skel.bones.size(), count = static_cast<usize>(out.frames) + 1;
        const auto timeOf = [&](usize f) { return f + 1 == count ? clip.duration * (clip.looping ? 0.999999f : 1.0f) : static_cast<f32>(f) / out.rate; };

        std::vector<Pose> dense(count);
        AnimSampleCursor cursor;
        for (usize f = 0; f < count; ++f) sampleClipFast(skel, clip, timeOf(f), dense[f], &cursor);
        Pose rest;
        rest.setRestPose(skel);
        const std::vector<Mat4> restModel = modelOf(skel, rest);
        const i32 root = rootOf(skel, out);
        if (clip.rootMotion && root >= 0)  // keys are set in place; the way it goes is a number of its own
        {
            const usize r = static_cast<usize>(root);
            const i32 p = skel.bones[r].parentIndex;
            const Mat4 toModel = p >= 0 ? restModel[static_cast<usize>(p)] : Mat4::identity(), toLocal = toModel.inverse();
            out.travel = toModel.transformVector(dense[count - 1].positions[r] - dense[0].positions[r]);
            if (!clip.rootMotionY) out.travel.y = 0.0f;
            const Vec3 way = toLocal.transformVector(out.travel);
            for (usize f = 0; f < count; ++f) dense[f].positions[r] -= way * (static_cast<f32>(f) / static_cast<f32>(count - 1));
        }

        std::vector<f32> reach(bones, 0.05f);  // how far a turn of this bone moves something
        for (usize b = 0; b < bones; ++b)
            for (i32 p = skel.bones[b].parentIndex; p >= 0; p = skel.bones[static_cast<usize>(p)].parentIndex)
                reach[static_cast<usize>(p)] = (std::max)(reach[static_cast<usize>(p)], (restModel[b].getTranslation() - restModel[static_cast<usize>(p)].getTranslation()).length());
        const f32 each = tolerance * 0.5f;  // errors add up along a limb
        std::vector<Vec3> v(count);
        std::vector<Quat> q(count);
        const auto apart = [](const Vec3& a, const Vec3& b) { return (a - b).length(); };
        for (usize b = 0; b < bones; ++b)
        {
            ClipSource::Bone row;
            row.name = skel.bones[b].name;
            const auto differs = [&](const auto& list, const auto& still, f32 by, auto&& off) { return std::any_of(list.begin(), list.end(), [&](const auto& x) { return off(x, still) > by; }); };
            const i32 p = skel.bones[b].parentIndex;
            const f32 unit = p >= 0 ? restModel[static_cast<usize>(p)].transformVector({ 0, 1, 0 }).length() : 1.0f;  // bones in centimetres below a small root
            for (usize f = 0; f < count; ++f) v[f] = dense[f].positions[b];
            if (differs(v, rest.positions[b], 1e-5f / unit, apart)) row.positions = fewest(v, out, each / unit, apart);
            const auto turned = [&](const Quat& x, const Quat& y) { return logOf(x.conjugate() * y).length() * reach[b]; };
            for (usize f = 0; f < count; ++f) q[f] = dense[f].rotations[b];
            if (differs(q, rest.rotations[b], 1e-5f, turned)) row.rotations = fewest(q, out, each, turned);
            for (usize f = 0; f < count; ++f) v[f] = dense[f].scales[b];
            if (differs(v, rest.scales[b], 1e-4f, apart)) row.scales = fewest(v, out, 0.002f, apart);
            const auto still = [](auto& keys) { if (keys.size() == 2 && stepOf(keys[0].value, keys[1].value).lengthSq() < 1e-12f) keys.pop_back(); };
            still(row.positions);
            still(row.rotations);
            still(row.scales);
            if (!row.positions.empty() || !row.rotations.empty() || !row.scales.empty()) out.bones.push_back(std::move(row));
        }
        const auto numbers = [&](const auto& rows, std::vector<ClipSource::Number>& to) {
            std::vector<f32> d(count);
            for (const auto& r : rows)
            {
                if (r.keys.empty()) continue;
                const content::FloatCurve c{ r.name, 0, r.keys };
                for (usize f = 0; f < count; ++f) d[f] = sampleFloatCurve(c, timeOf(f));
                to.push_back({ r.name, fewest(d, out, 0.002f, [](f32 a, f32 b) { return std::abs(a - b); }) });
            }
        };
        numbers(clip.morphs, out.morphs);
        numbers(clip.curves, out.curves);
        for (const auto& e : clip.events) out.events.push_back({ std::clamp(static_cast<i32>(std::lround(e.time * out.rate)), 0, out.frames), e.name, e.value });
        sortEvents(out);

        if (report)
        {
            *report = {};
            for (const auto& t : clip.tracks) report->keysBefore += static_cast<u32>(t.positions.size() + t.rotations.size() + t.scales.size());
            for (const auto& t : clip.compressed.tracks) report->keysBefore += t.posCount + t.rotCount + t.scaleCount;
            eachList(out, [&](RowKind, const std::string&, const auto& keys) { report->keysAfter += static_cast<u32>(keys.size()); });
            Pose now;
            for (usize f = 0; f < count; ++f)
            {
                sampleSource(skel, out, static_cast<f32>(f), now);
                const std::vector<Mat4> made = modelOf(skel, now), meant = modelOf(skel, dense[f]);
                for (usize i = 0; i < bones; ++i) report->worstMeters = (std::max)(report->worstMeters, (made[i].getTranslation() - meant[i].getTranslation()).length());
            }
        }
        return out;
    }

    // ---- keys ---------------------------------------------------------------------------------------------------------
    KeySet allKeys(const ClipSource& clip)
    {
        KeySet out;
        eachList(clip, [&](RowKind kind, const std::string& row, const auto& keys) { for (const auto& k : keys) out.insert({ kind, row, k.frame }); });
        for (const auto& e : clip.events) out.insert({ RowKind::Event, e.name, e.frame });
        return out;
    }

    std::vector<i32> keyFrames(const ClipSource& clip, RowKind kind, const std::string& row)
    {
        std::set<i32> out;
        eachList(clip, [&](RowKind k, const std::string& r, const auto& keys) { if (k == kind && r == row) for (const auto& key : keys) out.insert(key.frame); });
        if (kind == RowKind::Event) for (const auto& e : clip.events) if (e.name == row) out.insert(e.frame);
        return { out.begin(), out.end() };
    }

    void keyPose(ClipSource& clip, const SkeletonAsset& skel, const Pose& pose, std::span<const i32> bones, i32 frame)
    {
        const i32 root = rootOf(skel, clip);
        for (const i32 i : bones)
        {
            if (i < 0 || static_cast<usize>(i) >= skel.bones.size()) continue;
            const usize b = static_cast<usize>(i);
            const content::BoneInfo& rest = skel.bones[b];
            ClipSource::Bone& row = boneRow(clip, rest.name);
            const KeyEase fresh = newEase(clip, frame);
            setKey(row.rotations, { frame, pose.rotations[b].normalized(), easeAt(row.rotations, frame, fresh) });
            if (i == root || !row.positions.empty() || (pose.positions[b] - rest.restPosition).lengthSq() > 1e-10f)
            {
                // The first place that differs: it was at rest before.
                if (row.positions.empty() && i != root && frame != 0) setKey(row.positions, { 0, rest.restPosition, newEase(clip, 0) });
                setKey(row.positions, { frame, pose.positions[b], easeAt(row.positions, frame, fresh) });
            }
            if (!row.scales.empty() || (pose.scales[b] - rest.restScale).lengthSq() > 1e-8f)
            {
                if (row.scales.empty() && frame != 0) setKey(row.scales, { 0, rest.restScale, newEase(clip, 0) });
                setKey(row.scales, { frame, pose.scales[b], easeAt(row.scales, frame, fresh) });
            }
        }
    }

    void keyNumber(ClipSource& clip, RowKind kind, const std::string& row, i32 frame, f32 value)
    {
        if (kind == RowKind::Event)
        {
            for (auto& e : clip.events) if (e.name == row && e.frame == frame) { e.value = value; return; }
            clip.events.push_back({ frame, row, value });
            sortEvents(clip);
            return;
        }
        if (kind == RowKind::Bone || kind == RowKind::Handle) return;
        auto& r = numberRow(kind == RowKind::Morph ? clip.morphs : clip.curves, row);
        setKey(r.keys, { frame, value, easeAt(r.keys, frame, newEase(clip, frame)) });
    }

    void removeKeys(ClipSource& clip, const KeySet& set)
    {
        eachList(clip, [&](RowKind kind, const std::string& row, auto& keys) { std::erase_if(keys, [&](const auto& k) { return set.contains({ kind, row, k.frame }); }); });
        std::erase_if(clip.events, [&](const auto& e) { return set.contains({ RowKind::Event, e.name, e.frame }); });
        dropEmptyRows(clip);
    }

    ClipSource takeKeys(const ClipSource& clip, const KeySet& set)
    {
        ClipSource out = clip;
        eachList(out, [&](RowKind kind, const std::string& row, auto& keys) { std::erase_if(keys, [&](const auto& k) { return !set.contains({ kind, row, k.frame }); }); });
        std::erase_if(out.events, [&](const auto& e) { return !set.contains({ RowKind::Event, e.name, e.frame }); });
        dropEmptyRows(out);
        i32 first = clip.frames;
        for (const KeyRef& k : set) first = (std::min)(first, k.frame);
        eachList(out, [&](RowKind, const std::string&, auto& keys) { for (auto& k : keys) k.frame -= first; });
        for (auto& e : out.events) e.frame -= first;
        return out;
    }

    KeySet putKeys(ClipSource& clip, const ClipSource& taken, i32 at)
    {
        KeySet now;
        const auto put = [&](RowKind kind, const std::string& row, const auto& from, auto& to) {
            for (auto k : from)
            {
                k.frame += at;
                if (k.frame < 0 || k.frame > clip.frames) continue;
                setKey(to, k);
                now.insert({ kind, row, k.frame });
            }
        };
        for (const auto& b : taken.bones)
        {
            auto& to = boneRow(clip, b.name);
            put(RowKind::Bone, b.name, b.positions, to.positions);
            put(RowKind::Bone, b.name, b.rotations, to.rotations);
            put(RowKind::Bone, b.name, b.scales, to.scales);
        }
        for (const auto& h : taken.handles)
        {
            ClipSource::Handle* to = findHandle(clip, h.name);
            if (!to) { to = &clip.handles.emplace_back(h); to->hold.clear(); to->places.clear(); to->turns.clear(); to->bends.clear(); }
            put(RowKind::Handle, h.name, h.hold, to->hold);
            put(RowKind::Handle, h.name, h.places, to->places);
            put(RowKind::Handle, h.name, h.turns, to->turns);
            put(RowKind::Handle, h.name, h.bends, to->bends);
        }
        for (const auto& r : taken.morphs) put(RowKind::Morph, r.name, r.keys, numberRow(clip.morphs, r.name).keys);
        for (const auto& r : taken.curves) put(RowKind::Curve, r.name, r.keys, numberRow(clip.curves, r.name).keys);
        for (const auto& e : taken.events)
            if (const i32 f = e.frame + at; f >= 0 && f <= clip.frames) { keyNumber(clip, RowKind::Event, e.name, f, e.value); now.insert({ RowKind::Event, e.name, f }); }
        dropEmptyRows(clip);
        return now;
    }

    KeySet moveKeys(ClipSource& clip, const KeySet& set, i32 by, bool copy)
    {
        if (set.empty()) return set;
        i32 first = clip.frames, last = 0;
        for (const KeyRef& k : set) { first = (std::min)(first, k.frame); last = (std::max)(last, k.frame); }
        by = std::clamp(by, -first, clip.frames - last);
        if (by == 0) return set;
        const ClipSource taken = takeKeys(clip, set);
        if (!copy) removeKeys(clip, set);
        return putKeys(clip, taken, first + by);
    }

    void easeKeys(ClipSource& clip, const KeySet& set, KeyEase ease)
    {
        eachList(clip, [&](RowKind kind, const std::string& row, auto& keys) { for (auto& k : keys) if (set.contains({ kind, row, k.frame })) k.ease = ease; });
        for (auto& h : clip.handles) for (auto& k : h.hold) k.ease = KeyEase::Hold;  // held or not, nothing in between
    }

    void stretch(ClipSource& clip, i32 frames)
    {
        frames = (std::max)(frames, 1);
        const f32 by = static_cast<f32>(frames) / static_cast<f32>((std::max)(clip.frames, 1));
        const auto to = [&](i32 f) { return std::clamp(static_cast<i32>(std::lround(static_cast<f32>(f) * by)), 0, frames); };
        eachList(clip, [&](RowKind, const std::string&, auto& keys) {
            for (auto& k : keys) k.frame = to(k.frame);
            keys.erase(std::unique(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.frame == b.frame; }), keys.end());
        });
        for (auto& e : clip.events) e.frame = to(e.frame);
        clip.frames = frames;
    }

    // ---- poses ----------------------------------------------------------------------------------------------------------
    Pose mirrorPose(const SkeletonAsset& skel, std::span<const i32> mirror, const Pose& pose)
    {
        const usize n = skel.bones.size();
        Pose rest, out = pose;
        rest.setRestPose(skel);
        const std::vector<Mat4> restModel = modelOf(skel, rest), model = modelOf(skel, pose);
        const auto flipTurn  = [](const Quat& q) { return Quat{ q.x, -q.y, -q.z, q.w }; };
        const auto flipPlace = [](const Vec3& v) { return Vec3{ -v.x, v.y, v.z }; };
        std::vector<Quat> turn(n);  // of the new pose in the model
        for (usize i = 0; i < n; ++i)
        {
            const usize o = static_cast<usize>(mirror[i]);  // what it takes over
            turn[i] = (flipTurn(turnOf(model[o]) * turnOf(restModel[o]).conjugate()) * turnOf(restModel[i])).normalized();
            const i32 p = skel.bones[i].parentIndex, po = skel.bones[o].parentIndex;
            out.rotations[i] = ((p >= 0 ? turn[static_cast<usize>(p)].conjugate() : Quat::identity()) * turn[i]).normalized();
            const Vec3 moved = pose.positions[o] - rest.positions[o];
            const Vec3 inModel = flipPlace(po >= 0 ? restModel[static_cast<usize>(po)].transformVector(moved) : moved);
            out.positions[i] = rest.positions[i] + (p >= 0 ? restModel[static_cast<usize>(p)].inverse().transformVector(inModel) : inModel);
            out.scales[i] = pose.scales[o];
        }
        return out;
    }

    void mirrorHalf(ClipSource& clip, const SkeletonAsset& skel, std::span<const i32> mirror)
    {
        if (clip.frames % 2) ++clip.frames;
        clip.looping = true;
        const i32 half = clip.frames / 2;
        KeySet old;
        for (const KeyRef& k : allKeys(clip)) if (k.frame >= half) old.insert(k);
        removeKeys(clip, old);
        const ClipSource first = clip;
        std::vector<Pose> flipped(static_cast<usize>(half));
        const auto poseAt = [&](i32 f) -> const Pose& {
            Pose& p = flipped[static_cast<usize>(f)];
            if (p.positions.empty()) { Pose now; sampleSource(skel, first, static_cast<f32>(f), now); p = mirrorPose(skel, mirror, now); }
            return p;
        };
        // By whole poses, not bone by bone: the bones above count too, and left and right need not rest in the same way.
        for (const auto& b : first.bones)
        {
            const i32 i = skel.findBone(b.name);
            if (i < 0) continue;
            for (usize o = 0; o < mirror.size(); ++o)
            {
                if (mirror[o] != i) continue;
                auto& to = boneRow(clip, skel.bones[o].name);
                for (const auto& k : b.positions) setKey(to.positions, { k.frame + half, poseAt(k.frame).positions[o], k.ease });
                for (const auto& k : b.rotations) setKey(to.rotations, { k.frame + half, poseAt(k.frame).rotations[o], k.ease });
                for (const auto& k : b.scales) setKey(to.scales, { k.frame + half, poseAt(k.frame).scales[o], k.ease });
            }
        }
        const auto other = [](const std::string& name) { const std::string s = content::otherSide(name); return s.empty() ? name : s; };
        const auto across = [&](const std::string& bone) {
            const i32 i = skel.findBone(bone);
            for (usize o = 0; o < mirror.size(); ++o) if (i >= 0 && mirror[o] == i) return skel.bones[o].name;
            return bone;
        };
        if (!first.handles.empty())
        {
            Pose rest, now;
            rest.setRestPose(skel);
            const std::vector<Mat4> restModel = modelOf(skel, rest);
            std::set<std::string> names;
            for (const auto& h : first.handles) { names.insert(h.name); names.insert(across(h.name)); }
            for (const std::string& name : names)  // each half says first whether the limb is held in it
            {
                const std::string from = across(name);
                const ClipSource::Handle* h = handleOf(first, from);
                ClipSource::Handle* to = findHandle(clip, name);
                if (!to)
                {
                    to = &clip.handles.emplace_back();
                    to->name = name; to->upper = across(h->upper); to->middle = across(h->middle);
                    to->follows = h->follows.empty() || h->follows[0] == '#' ? h->follows : across(h->follows);
                    to->straight = { -h->straight.x, h->straight.y, h->straight.z };
                }
                setKey(to->hold, { 0, holdAt(first, name, 0.0f), handleOf(first, name) ? easeAt(to->hold, 0, KeyEase::Hold) : KeyEase::Hold });
                setKey(to->hold, { half, holdAt(first, from, 0.0f), h ? easeAt(h->hold, 0, KeyEase::Hold) : KeyEase::Hold });
                if (!h) continue;
                for (const auto& k : h->hold) setKey(to->hold, { k.frame + half, k.value, k.ease });
                for (const auto& k : h->bends) setKey(to->bends, { k.frame + half, -k.value, k.ease });
                const i32 b = skel.findBone(from), o = skel.findBone(name);
                if (b < 0 || o < 0) continue;
                const Quat restFrom = turnOf(restModel[static_cast<usize>(b)]), restTo = turnOf(restModel[static_cast<usize>(o)]);
                std::set<i32> frames;
                for (const auto& k : h->places) frames.insert(k.frame);
                for (const auto& k : h->turns) frames.insert(k.frame);
                for (const i32 f : frames)
                {
                    sampleSource(skel, first, static_cast<f32>(f), now);
                    const Place p = handleAt(skel, first, *h, static_cast<f32>(f), modelOf(skel, now));
                    const Quat q = p.turn * restFrom.conjugate();
                    setHandle(clip, skel, *to, f + half, { { -p.at.x, p.at.y, p.at.z }, (Quat{ q.x, -q.y, -q.z, q.w } * restTo).normalized() }, modelOf(skel, poseAt(f)));
                    for (auto& k : to->places) if (k.frame == f + half) k.ease = easeAt(h->places, f, k.ease);
                    for (auto& k : to->turns) if (k.frame == f + half) k.ease = easeAt(h->turns, f, k.ease);
                }
            }
        }
        for (const auto& r : first.morphs) for (const auto& k : r.keys) setKey(numberRow(clip.morphs, other(r.name)).keys, { k.frame + half, k.value, k.ease });
        for (const auto& r : first.curves) for (const auto& k : r.keys) setKey(numberRow(clip.curves, other(r.name)).keys, { k.frame + half, k.value, k.ease });
        for (const auto& e : first.events) clip.events.push_back({ e.frame + half, other(e.name), e.value });
        sortEvents(clip);
    }

    Limbs limbsOf(const SkeletonAsset& skel)
    {
        using B = HumanoidBone;
        const BoneMap m = suggestBoneMap(skel);
        Limbs out;
        out.arms[0] = { m.boneIndex(B::LeftUpperArm), m.boneIndex(B::LeftForearm), m.boneIndex(B::LeftHand) };
        out.arms[1] = { m.boneIndex(B::RightUpperArm), m.boneIndex(B::RightForearm), m.boneIndex(B::RightHand) };
        out.legs[0] = { m.boneIndex(B::LeftThigh), m.boneIndex(B::LeftShin), m.boneIndex(B::LeftFoot) };
        out.legs[1] = { m.boneIndex(B::RightThigh), m.boneIndex(B::RightShin), m.boneIndex(B::RightFoot) };
        out.hips = m.boneIndex(B::Hips);
        out.head = m.boneIndex(B::Head);
        out.facing = m.facing.lengthSq() > 0.1f ? m.facing.normalized() : Vec3{ 0, 0, 1 };
        return out;
    }

    // ---- handles --------------------------------------------------------------------------------------------------------
    void placeLimb(const SkeletonAsset& skel, Pose& pose, const LimbGoal& g)
    {
        if (!g.limb.whole() || g.weight <= 1e-4f) return;
        const usize three[3] = { static_cast<usize>(g.limb.upper), static_cast<usize>(g.limb.middle), static_cast<usize>(g.limb.end) };
        const Quat was[3] = { pose.rotations[three[0]], pose.rotations[three[1]], pose.rotations[three[2]] };
        bendLimb(skel, pose, g.limb, g.place, g.turn, g.straight, g.bend);
        if (g.weight < 0.9999f) for (usize i = 0; i < 3; ++i) pose.rotations[three[i]] = Quat::slerp(was[i], pose.rotations[three[i]], g.weight);
    }

    const ClipSource::Handle* handleOf(const ClipSource& clip, const std::string& bone) { return findHandle(const_cast<ClipSource&>(clip), bone); }
    f32 holdAt(const ClipSource& clip, const std::string& bone, f32 frame)
    {
        const ClipSource::Handle* h = handleOf(clip, bone);
        return h && !h->places.empty() ? std::clamp(at(h->hold, frame, clip, 1.0f), 0.0f, 1.0f) : 0.0f;
    }

    // Those that are held at a frame, one that follows another one after it.
    static std::vector<const ClipSource::Handle*> heldInOrder(const SkeletonAsset& skel, const ClipSource& clip, f32 frame)
    {
        std::vector<const ClipSource::Handle*> left, out;
        for (const auto& h : clip.handles) if (holdAt(clip, h.name, frame) > 1e-4f) left.push_back(&h);
        while (!left.empty())
        {
            auto next = std::find_if(left.begin(), left.end(), [&](const auto* h) {
                const i32 b = h->follows.empty() ? -1 : skel.findBone(h->follows);
                return std::none_of(left.begin(), left.end(), [&](const auto* o) { return o != h && movedBy(skel, *o, b); });
            });
            if (next == left.end()) next = left.begin();
            out.push_back(*next);
            left.erase(next);
        }
        return out;
    }

    void applyHandles(const SkeletonAsset& skel, const ClipSource& clip, f32 frame, Pose& pose)
    {
        if (clip.handles.empty()) return;
        for (const ClipSource::Handle* held : heldInOrder(skel, clip, frame))
        {
            const ClipSource::Handle& h = *held;
            LimbGoal g;
            g.limb = { skel.findBone(h.upper), skel.findBone(h.middle), skel.findBone(h.name) };
            if (!g.limb.whole()) continue;
            const Place p = handleAt(skel, clip, h, frame, modelOf(skel, pose));
            g.straight = h.straight;
            g.place    = p.at;
            g.turn     = p.turn;
            g.bend     = at(h.bends, frame, clip, 0.0f);
            g.weight   = holdAt(clip, h.name, frame);
            placeLimb(skel, pose, g);
        }
    }

    void keepHeld(const SkeletonAsset& skel, const ClipSource& clip, f32 frame, Pose& pose, i32 moved)
    {
        if (clip.handles.empty() || moved < 0) return;
        ClipSource bare = clip, others = clip;
        bare.handles.clear();
        std::erase_if(others.handles, [&](const auto& h) { return holdAt(clip, h.name, frame) <= 1e-4f || skel.findBone(h.upper) == moved || skel.findBone(h.middle) == moved || skel.findBone(h.name) == moved; });
        if (others.handles.empty()) return;
        Pose free;  // elbows and knees swing from where the bones have them
        sampleSource(skel, bare, frame, free);
        for (const auto& h : others.handles) for (const std::string* name : { &h.upper, &h.middle, &h.name }) if (const i32 b = skel.findBone(*name); b >= 0) pose.rotations[static_cast<usize>(b)] = free.rotations[static_cast<usize>(b)];
        applyHandles(skel, others, frame, pose);
    }

    void keyHeldPose(ClipSource& clip, const SkeletonAsset& skel, const Pose& pose, std::span<const i32> bones, i32 frame, i32 moved)
    {
        std::set<i32> plain(bones.begin(), bones.end());
        std::vector<std::string> posed;
        for (const auto* h : heldInOrder(skel, clip, static_cast<f32>(frame)))
        {
            bool touched = false, own = moved < 0;
            for (const std::string* name : { &h->upper, &h->middle, &h->name }) { const i32 b = skel.findBone(*name); touched |= plain.erase(b) > 0; own |= b == moved; }
            if (touched && own) posed.push_back(h->name);
        }
        const std::vector<i32> rest(plain.begin(), plain.end());
        keyPose(clip, skel, pose, rest, frame);
        for (const std::string& name : posed) keyHandle(clip, skel, name, frame, pose);
    }

    Pose blendSavedPose(const SkeletonAsset& skel, const Pose& now, const ClipSource& saved, std::span<const i32> mirror, f32 weight, i32 below)
    {
        const usize n = skel.bones.size();
        std::vector<u8> turns(n, 0), places(n, 0);
        for (const auto& row : saved.bones) if (const i32 b = skel.findBone(row.name); b >= 0) { turns[static_cast<usize>(b)] = !row.rotations.empty(); places[static_cast<usize>(b)] = !row.positions.empty(); }
        Pose to, out = now;
        sampleSource(skel, saved, 0.0f, to);
        if (mirror.size() == n)
        {
            to = mirrorPose(skel, mirror, to);
            const std::vector<u8> t = turns, p = places;
            for (usize b = 0; b < n; ++b) if (mirror[b] >= 0) { turns[b] = t[static_cast<usize>(mirror[b])]; places[b] = p[static_cast<usize>(mirror[b])]; }
        }
        for (usize b = 0; b < n; ++b)
        {
            if (below >= 0 && !above(skel, below, static_cast<i32>(b))) continue;
            if (turns[b]) out.rotations[b] = Quat::slerp(now.rotations[b], to.rotations[b], weight).normalized();
            if (places[b]) out.positions[b] = now.positions[b] + (to.positions[b] - now.positions[b]) * weight;
        }
        return out;
    }

    bool switchHandle(ClipSource& clip, const SkeletonAsset& skel, const Limbs& limbs, const std::string& bone, i32 frame, const Pose& pose, bool held)
    {
        ClipSource::Handle* h = findHandle(clip, bone);
        if (!h)
        {
            if (!held) return true;
            const i32 end = skel.findBone(bone);
            for (i32 k = 0; k < 4 && !h; ++k)
            {
                const Limbs::Limb& l = k < 2 ? limbs.arms[k] : limbs.legs[k - 2];
                if (end < 0 || l.end != end || !l.whole()) continue;
                h = &clip.handles.emplace_back();
                h->name     = bone;
                h->upper    = skel.bones[static_cast<usize>(l.upper)].name;
                h->middle   = skel.bones[static_cast<usize>(l.middle)].name;
                h->straight = k < 2 ? -limbs.facing : limbs.facing;
            }
            if (!h) return false;
        }
        if (h->hold.empty() && frame > 0) setKey(h->hold, { 0, h->places.empty() ? 0.0f : 1.0f, KeyEase::Hold });
        setKey(h->hold, { frame, held ? 1.0f : 0.0f, KeyEase::Hold });
        if (held) { keyHandle(clip, skel, bone, frame, pose); return true; }
        const i32 three[3] = { skel.findBone(h->upper), skel.findBone(h->middle), skel.findBone(h->name) };
        keyPose(clip, skel, pose, three, frame);
        return true;
    }

    void keyHandle(ClipSource& clip, const SkeletonAsset& skel, const std::string& bone, i32 frame, const Pose& pose)
    {
        ClipSource::Handle* h = findHandle(clip, bone);
        const i32 b = skel.findBone(bone);
        if (!h || b < 0) return;
        const std::vector<Mat4> model = modelOf(skel, pose);
        setHandle(clip, skel, *h, frame, { model[static_cast<usize>(b)].getTranslation(), turnOf(model[static_cast<usize>(b)]) }, model);
        const i32 middle = skel.findBone(h->middle);
        const f32 bend = middle >= 0 ? bendTowards(skel, clip, bone, static_cast<f32>(frame), model[static_cast<usize>(middle)].getTranslation()) : 0.0f;
        if (!h->bends.empty() || std::abs(bend) > 0.2f) keyBend(clip, bone, frame, bend);
    }

    f32 bendTowards(const SkeletonAsset& skel, const ClipSource& clip, const std::string& bone, f32 frame, const Vec3& to)
    {
        const auto acrossLine = [](const Vec3& v, const Vec3& line) { return v - line * Vec3::dot(v, line); };
        ClipSource plain = clip;
        const ClipSource::Handle* h = nullptr;
        for (auto& x : plain.handles) if (x.name == bone) { x.bends.clear(); x.hold.clear(); h = &x; }
        if (!h) return 0.0f;
        Pose pose;
        sampleSource(skel, plain, frame, pose);
        const std::vector<Mat4> m = modelOf(skel, pose);
        const auto at = [&](const std::string& name) { const i32 b = skel.findBone(name); return b >= 0 ? m[static_cast<usize>(b)].getTranslation() : Vec3{}; };
        const Vec3 a = at(h->upper), line = (at(h->name) - a).normalized(), is = acrossLine(at(h->middle) - a, line), want = acrossLine(to - a, line);
        if (is.lengthSq() < 1e-8f || want.lengthSq() < 1e-8f) return 0.0f;
        return std::atan2(Vec3::dot(Vec3::cross(is, want), line), Vec3::dot(is, want)) * 180.0f / kPi;
    }

    void keyBend(ClipSource& clip, const std::string& bone, i32 frame, f32 degrees)
    {
        ClipSource::Handle* h = findHandle(clip, bone);
        if (!h) return;
        const f32 was = at(h->bends, static_cast<f32>(frame), clip, 0.0f);  // the short way round from there
        setKey(h->bends, { frame, was + std::remainder(degrees - was, 360.0f), easeAt(h->bends, frame, newEase(clip, frame)) });
    }

    bool followWith(ClipSource& clip, const SkeletonAsset& skel, const std::string& bone, const std::string& follows)
    {
        ClipSource::Handle* h = findHandle(clip, bone);
        if (!h) return false;
        if (h->follows == follows) return true;
        std::string next = follows;
        for (usize steps = 0; !next.empty() && next[0] != '#'; ++steps)  // what it follows must not hang on it, also not by way of another handle
        {
            const i32 b = skel.findBone(next);
            if (b < 0 || steps > clip.handles.size() || movedBy(skel, *h, b)) return false;
            const auto by = std::find_if(clip.handles.begin(), clip.handles.end(), [&](const auto& o) { return &o != h && movedBy(skel, o, b); });
            next = by == clip.handles.end() ? std::string() : by->follows;
        }
        std::set<i32> frames;
        for (const auto& k : h->places) frames.insert(k.frame);
        for (const auto& k : h->turns) frames.insert(k.frame);
        struct Was { i32 frame; Place place; std::vector<Mat4> model; };
        std::vector<Was> was;
        Pose pose;
        for (const i32 f : frames)
        {
            sampleSource(skel, clip, static_cast<f32>(f), pose);
            Was w{ f, {}, modelOf(skel, pose) };
            w.place = handleAt(skel, clip, *h, static_cast<f32>(f), w.model);
            was.push_back(std::move(w));
        }
        h->follows = follows;
        for (const Was& w : was) setHandle(clip, skel, *h, w.frame, w.place, w.model);
        return true;
    }

    bool pullBone(const SkeletonAsset& skel, const Limbs& limbs, Pose& pose, i32 bone, const Vec3& to, bool feetStay)
    {
        if (bone < 0 || static_cast<usize>(bone) >= skel.bones.size()) return false;
        const std::vector<Mat4> model = modelOf(skel, pose);
        const i32 parent = skel.bones[static_cast<usize>(bone)].parentIndex;
        if (parent < 0 || bone == limbs.hips)
        {
            const Pins pins = pinFeet(skel, limbs, pose, bone, feetStay);
            pose.positions[static_cast<usize>(bone)] = parent >= 0 ? model[static_cast<usize>(parent)].inverse().transformPoint(to) : to;
            holdFeet(skel, limbs, pose, pins);
            return true;
        }
        for (i32 k = 0; k < 4; ++k)
        {
            const Limbs::Limb& l = k < 2 ? limbs.arms[k] : limbs.legs[k - 2];
            if (l.end != bone || !l.whole()) continue;
            bendLimb(skel, pose, l, to, turnOf(model[static_cast<usize>(bone)]), k < 2 ? -limbs.facing : limbs.facing);
            return true;
        }
        if (parent == limbs.hips || skel.bones[static_cast<usize>(parent)].parentIndex < 0) return false;  // it would turn the whole body
        const Vec3 pivot = model[static_cast<usize>(parent)].getTranslation(), now = model[static_cast<usize>(bone)].getTranslation();
        if ((now - pivot).lengthSq() < 1e-8f || (to - pivot).lengthSq() < 1e-8f) return false;
        setModelTurn(skel, model, pose, parent, (turnFromTo(now - pivot, to - pivot) * turnOf(model[static_cast<usize>(parent)])).normalized());
        return true;
    }

    void turnBone(const SkeletonAsset& skel, const Limbs& limbs, Pose& pose, i32 bone, const Quat& turn, bool feetStay)
    {
        if (bone < 0 || static_cast<usize>(bone) >= skel.bones.size()) return;
        const Pins pins = pinFeet(skel, limbs, pose, bone, feetStay);
        setModelTurn(skel, modelOf(skel, pose), pose, bone, turn);
        holdFeet(skel, limbs, pose, pins);
    }
}
