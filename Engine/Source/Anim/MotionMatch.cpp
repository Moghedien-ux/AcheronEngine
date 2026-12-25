// T26.11: motion matching. See MotionMatch.h.
#include <Acheron/Anim/MotionMatch.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <xmmintrin.h>

namespace acheron::anim
{
    using content::AnimClipAsset;
    using content::AssetDatabase;
    using content::SkeletonAsset;

    namespace
    {
        std::atomic<bool> g_on{ true };
        std::atomic<u64> g_searches{ 0 }, g_searchNs{ 0 }, g_plays{ 0 }, g_playNs{ 0 };

        struct Known { u64 skeleton; MatchDef def; std::shared_ptr<const MatchSet> set; };
        std::mutex g_mutex;
        std::vector<Known> g_known;  // a set is made once for all characters that share it

        bool sameDef(const MatchDef& a, const MatchDef& b)
        {
            return a.clips == b.clips && a.settings.path == b.settings.path && a.settings.body == b.settings.body && a.settings.feet == b.settings.feet;
        }
        bool upToDate(const MatchSet& set, const AssetDatabase& assets)
        {
            for (const MatchSet::Clip& c : set.clips)
                if (const AnimClipAsset* a = assets.animClip(c.id); !a || a->revision != c.revision) return false;
            return true;
        }
        std::shared_ptr<const MatchSet> setFor(const SkeletonAsset& skel, const AssetDatabase& assets, const MatchDef& def)
        {
            const std::scoped_lock lock(g_mutex);
            for (Known& k : g_known)
            {
                if (k.skeleton != skel.id || !sameDef(k.def, def)) continue;
                if (!upToDate(*k.set, assets)) k.set = buildMatchSet(skel, assets, def);
                return k.set;
            }
            std::erase_if(g_known, [](const Known& k) { return k.set.use_count() == 1; });
            g_known.push_back({ skel.id, def, buildMatchSet(skel, assets, def) });
            return g_known.back().set;
        }

        f32 yawOf(const Quat& q) noexcept { const Vec3 a = q.rotate({ 0, 0, 1 }); return std::atan2(a.x, a.z); }
        Vec3 turned(const Vec3& v, f32 yaw) noexcept { const f32 c = std::cos(yaw), s = std::sin(yaw); return { v.x * c + v.z * s, v.y, v.z * c - v.x * s }; }
        Vec3 flat(const Vec3& v) noexcept { return { v.x, 0.0f, v.z }; }

        // Where a bone is in the model
        Vec3 placeOf(const SkeletonAsset& skel, const Pose& pose, i32 bone)
        {
            Vec3 at{};
            for (i32 b = bone; b >= 0; b = skel.bones[static_cast<usize>(b)].parentIndex)
            {
                const usize i = static_cast<usize>(b);
                at = pose.positions[i] + pose.rotations[i].rotate({ at.x * pose.scales[i].x, at.y * pose.scales[i].y, at.z * pose.scales[i].z });
            }
            return at;
        }

        void samplePlace(const SkeletonAsset& skel, const AnimClipAsset& clip, f32 time, Pose& out, AnimSampleCursor* cursor)
        {
            sampleClipFast(skel, clip, time, out, cursor);
            if (clip.rootMotion) stripRootMotionFromPose(skel, clip, out, cursor);
        }

        struct Way { std::vector<Vec3> at; std::vector<f32> yaw; Vec3 speed{}; f32 turn{ 0.0f }; };  // by moment, and one more for a loop
    }

    void setMotionMatchingEnabled(bool enabled) noexcept { g_on = enabled; }
    bool motionMatchingEnabled() noexcept { return g_on; }

    MatchStats matchStats() noexcept
    {
        MatchStats s{ g_searches, g_plays, static_cast<f64>(g_searchNs) * 1e-6, static_cast<f64>(g_playNs) * 1e-6, 0, 0 };
        const std::scoped_lock lock(g_mutex);
        s.sets = static_cast<u32>(g_known.size());
        for (const Known& k : g_known) s.moments += k.set->moments;
        return s;
    }

    std::shared_ptr<const MatchSet> buildMatchSet(const SkeletonAsset& skel, const AssetDatabase& assets, const MatchDef& def)
    {
        const auto began = std::chrono::steady_clock::now();
        auto made = std::make_shared<MatchSet>();
        MatchSet& set = *made;
        const LegRig rig = findLegs(skel, def.settings.feet);
        set.legs = rig;
        std::vector<i32> feet;
        for (const Leg& l : rig.legs) if (!l.bones.empty() && feet.size() < 4) feet.push_back(l.bones.back());
        const i32 body = rig.body >= 0 ? rig.body : 0;
        const u32 used = kMatchPath + 3 + static_cast<u32>(feet.size()) * 6;
        set.width = (used + 3) & ~3u;

        std::vector<f32> raw;
        Pose pose;
        std::vector<Vec3> places;  // by moment: the body, then the feet
        const usize per = 1 + feet.size();
        for (const u64 id : def.clips)
        {
            const AnimClipAsset* clip = assets.animClip(id);
            if (!clip || clip->duration < 1e-3f) { ++set.skipped; continue; }
            MatchSet::Clip c{};
            c.id = id; c.revision = clip->revision; c.duration = clip->duration; c.loops = clip->looping; c.travels = clip->rootMotion;
            const u32 steps = (std::max)(1u, static_cast<u32>(std::lround(clip->duration * 30.0f)));
            c.count = clip->looping ? steps : steps + 1;
            c.step  = clip->duration / static_cast<f32>(steps);
            c.first = set.moments;
            if (set.moments + c.count > 60000 || set.clips.size() >= 65000) { ++set.skipped; continue; }

            Way way;
            AnimSampleCursor cursor;
            places.assign(static_cast<usize>(steps + 1) * per, {});
            for (u32 i = 0; i <= steps; ++i)
            {
                const f32 t = (std::min)(static_cast<f32>(i) * c.step, clip->duration - (i == steps ? 1e-5f : 0.0f));
                samplePlace(skel, *clip, t, pose, &cursor);
                places[i * per] = placeOf(skel, pose, body);
                for (usize f = 0; f < feet.size(); ++f) places[i * per + 1 + f] = placeOf(skel, pose, feet[f]);
                if (i == 0) { way.at.push_back({}); way.yaw.push_back(0.0f); continue; }
                Vec3 at = way.at.back();
                f32 yaw = way.yaw.back();
                if (clip->rootMotion)
                {
                    const RootMotionDelta d = extractRootMotion(skel, *clip, static_cast<f32>(i - 1) * c.step, t, &cursor);
                    at += turned(flat(d.translation), yaw);
                    yaw += yawOf(d.rotation);
                }
                way.at.push_back(at);
                way.yaw.push_back(yaw);
            }
            if (!clip->rootMotion && clip->looping && !feet.empty())
            {
                // It goes on the spot: the ground moves with the foot that stands, which is the lowest one.
                Vec3 sum{};
                for (u32 i = 0; i < steps; ++i)
                {
                    usize low = 1;
                    for (usize f = 2; f < per; ++f) if (places[i * per + f].y + places[(i + 1) * per + f].y < places[i * per + low].y + places[(i + 1) * per + low].y) low = f;
                    sum += flat(places[i * per + low] - places[(i + 1) * per + low]);
                }
                c.ground = sum / clip->duration;
                if (c.ground.length() < 0.15f) c.ground = {};
                for (u32 i = 0; i <= steps; ++i) way.at[i] = c.ground * (static_cast<f32>(i) * c.step);
            }
            // How a clip that ends goes on after it
            const u32 tail = (std::min)(steps, 3u);
            way.speed = (way.at[steps] - way.at[steps - tail]) / (static_cast<f32>(tail) * c.step);
            if (way.speed.length() < 0.1f) way.speed = {};
            f32 gone = 0.0f;
            for (u32 i = 1; i <= steps; ++i) gone += (way.at[i] - way.at[i - 1]).length();
            c.speed = gone / clip->duration;
            if (clip->looping) set.front += way.at[steps];

            const auto wayAt = [&](f32 moment, Vec3& at, f32& yaw) {
                if (moment >= static_cast<f32>(steps) && !clip->looping)
                {
                    at = way.at[steps] + way.speed * ((moment - static_cast<f32>(steps)) * c.step);
                    yaw = way.yaw[steps];
                    return;
                }
                Vec3 base{};
                f32 turn = 0.0f;
                while (moment >= static_cast<f32>(steps)) { base += turned(way.at[steps], turn); turn += way.yaw[steps]; moment -= static_cast<f32>(steps); }
                while (moment < 0.0f) { moment += static_cast<f32>(steps); turn -= way.yaw[steps]; base -= turned(way.at[steps], turn); }
                const u32 i = (std::min)(static_cast<u32>(moment), steps - 1);
                const f32 part = moment - static_cast<f32>(i);
                at = base + turned(way.at[i] + (way.at[i + 1] - way.at[i]) * part, turn);
                yaw = turn + way.yaw[i] + (way.yaw[i + 1] - way.yaw[i]) * part;
            };
            for (u32 i = 0; i < c.count; ++i)
            {
                const f32 here = static_cast<f32>(i);
                Vec3 at0{}; f32 yaw0 = 0.0f;
                wayAt(here, at0, yaw0);
                const usize r = raw.size();
                u8 stands = 0;
                raw.resize(r + set.width, 0.0f);
                f32* row = raw.data() + r;
                for (u32 k = 0; k < 3; ++k)
                {
                    Vec3 at{}; f32 yaw = 0.0f;
                    wayAt(here + kMatchAhead[k] / c.step, at, yaw);
                    const Vec3 to = turned(at - at0, -yaw0);
                    row[k * 4] = to.x; row[k * 4 + 1] = to.z; row[k * 4 + 2] = std::sin(yaw - yaw0); row[k * 4 + 3] = std::cos(yaw - yaw0);
                }
                // Speeds over the ground, from the moment before to the one after
                const u32 a = i > 0 ? i - 1 : (clip->looping ? steps - 1 : 0), b = i < steps ? i + 1 : steps;
                const bool wraps = i == 0 && clip->looping;
                const f32 span = static_cast<f32>(wraps ? 2 : b - a) * c.step;
                Vec3 pa{}, pb{}; f32 ya = 0.0f, yb = 0.0f;
                wayAt(wraps ? -1.0f : static_cast<f32>(a), pa, ya);
                wayAt((std::min)(static_cast<f32>(b), static_cast<f32>(steps) - (clip->looping ? 1e-3f : 0.0f)), pb, yb);
                for (usize p = 0; p < per; ++p)
                {
                    const Vec3 from = pa + turned(places[a * per + p], ya), to = pb + turned(places[b * per + p], yb);
                    const Vec3 speed = turned((to - from) / span, -yaw0), at = places[i * per + p];
                    f32* q = row + kMatchPath + (p == 0 ? 0 : 3 + (p - 1) * 6);
                    if (p > 0) { q[0] = at.x; q[1] = at.y; q[2] = at.z; q += 3; }
                    if (p > 0 && speed.length() < 0.2f * rig.height) stands |= static_cast<u8>(1u << (p - 1));
                    q[0] = speed.x; q[1] = speed.y; q[2] = speed.z;
                }
                set.stands.push_back(stands);
                set.speed.push_back(turned((pb - pa) / span, -yaw0));
                set.restTurn.push_back(clip->looping ? 0.0f : way.yaw[steps] - yaw0);
                set.clipOf.push_back(static_cast<u16>(set.clips.size()));
                set.target.push_back(clip->looping || (static_cast<f32>(steps - (std::min)(i, steps)) * c.step > 0.2f) ? 1 : 0);
            }
            set.moments += c.count;
            set.clips.push_back(c);
        }

        if (set.front.length() > 0.5f) set.front = set.front.normalized(); else set.front = {};

        // Numbers of one kind share their spread, so that metres, metres per second and directions can be added up.
        set.weight.assign(set.width, 0.0f);
        const auto weigh = [&](std::initializer_list<u32> which, f32 least, f32 how) {
            f64 var = 0.0;
            for (const u32 w : which)
            {
                f64 sum = 0.0, sq = 0.0;
                for (u32 m = 0; m < set.moments; ++m) { const f64 v = raw[static_cast<usize>(m) * set.width + w]; sum += v; sq += v * v; }
                const f64 n = (std::max)(set.moments, 1u);
                var += sq / n - (sum / n) * (sum / n);
            }
            const f32 spread = (std::max)(static_cast<f32>(std::sqrt((std::max)(var / static_cast<f64>(which.size()), 0.0))), least);
            for (const u32 w : which) set.weight[w] = how / spread;
        };
        for (u32 k = 0; k < 3; ++k)
        {
            weigh({ k * 4, k * 4 + 1 }, 0.05f, def.settings.path);
            weigh({ k * 4 + 2, k * 4 + 3 }, 0.1f, def.settings.path * 1.5f);
        }
        weigh({ kMatchPath, kMatchPath + 1, kMatchPath + 2 }, 0.1f, def.settings.body);
        for (u32 f = 0; f < feet.size(); ++f)
        {
            const u32 w = kMatchPath + 3 + f * 6;
            weigh({ w, w + 1, w + 2 }, 0.03f, def.settings.body * 0.75f);
            weigh({ w + 3, w + 4, w + 5 }, 0.2f, def.settings.body);
        }
        set.rows = std::move(raw);
        const u32 blocks = (set.moments + kMatchBlock - 1) / kMatchBlock;
        set.low.assign(static_cast<usize>(blocks) * set.width, 1e30f);
        set.high.assign(static_cast<usize>(blocks) * set.width, -1e30f);
        for (u32 m = 0; m < set.moments; ++m)
            for (u32 w = 0; w < set.width; ++w)
            {
                f32& v = set.rows[static_cast<usize>(m) * set.width + w];
                v *= set.weight[w];
                const usize b = static_cast<usize>(m / kMatchBlock) * set.width + w;
                set.low[b] = (std::min)(set.low[b], v);
                set.high[b] = (std::max)(set.high[b], v);
            }
        set.buildMs = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - began).count();
        return made;
    }

    void writeWishedPath(const MatchSettings& settings, const Vec3& now, const MatchWish& wish, f32 out[kMatchPath]) noexcept
    {
        const f32 reach = (std::max)(settings.reach, 0.02f);
        for (u32 k = 0; k < 3; ++k)
        {
            const f32 t = kMatchAhead[k], left = std::exp(-t / reach);
            const Vec3 to = flat(wish.speed) * t + flat(now - wish.speed) * (reach * (1.0f - left));
            const f32 yaw = wish.turn * (1.0f - left);
            out[k * 4] = to.x; out[k * 4 + 1] = to.z; out[k * 4 + 2] = std::sin(yaw); out[k * 4 + 3] = std::cos(yaw);
        }
    }

    u32 findMoment(const MatchSet& set, const f32* row, u32 from, u32 to, bool bodyToo, f32& cost) noexcept
    {
        const u32 width = bodyToo ? set.width : kMatchPath;
        f32 best = 1e30f;
        u32 at = kInvalidIndex;
        const auto sum4 = [](__m128 v) { alignas(16) f32 f[4]; _mm_store_ps(f, v); return f[0] + f[1] + f[2] + f[3]; };
        const __m128 zero = _mm_setzero_ps();
        for (u32 b = 0; b * kMatchBlock < set.moments; ++b)
        {
            const f32* low = set.low.data() + static_cast<usize>(b) * set.width;
            const f32* high = set.high.data() + static_cast<usize>(b) * set.width;
            __m128 out = zero;  // how far the row is out of the bounds of these 16: none of them is nearer
            for (u32 w = 0; w < width; w += 4)
            {
                const __m128 q = _mm_loadu_ps(row + w);
                const __m128 d = _mm_add_ps(_mm_max_ps(_mm_sub_ps(_mm_loadu_ps(low + w), q), zero), _mm_max_ps(_mm_sub_ps(q, _mm_loadu_ps(high + w)), zero));
                out = _mm_add_ps(out, _mm_mul_ps(d, d));
            }
            if (sum4(out) >= best) continue;
            const u32 end = (std::min)((b + 1) * kMatchBlock, set.moments);
            for (u32 m = b * kMatchBlock; m < end; ++m)
            {
                if (!set.target[m] || (m >= from && m < to)) continue;
                const f32* r = set.rows.data() + static_cast<usize>(m) * set.width;
                __m128 s = zero;
                for (u32 w = 0; w < width; w += 4)
                {
                    const __m128 d = _mm_sub_ps(_mm_loadu_ps(r + w), _mm_loadu_ps(row + w));
                    s = _mm_add_ps(s, _mm_mul_ps(d, d));
                }
                if (const f32 c = sum4(s); c < best) { best = c; at = m; }
            }
        }
        cost = best;
        return at;
    }

    namespace
    {
        u32 momentOf(const MatchSet::Clip& c, f32 time) noexcept
        {
            f32 t = time;
            if (c.loops) { t = std::fmod(t, c.duration); if (t < 0.0f) t += c.duration; }
            return c.first + (std::min)(static_cast<u32>((std::max)(t, 0.0f) / c.step + 0.5f), c.loops ? 0xffffffffu : c.count - 1) % c.count;
        }

        const AnimClipAsset* clipOf(const MatchRun& run, const AssetDatabase& assets)
        {
            return run.clip >= 0 && static_cast<usize>(run.clip) < run.set->clips.size() ? assets.animClip(run.set->clips[static_cast<usize>(run.clip)].id) : nullptr;
        }

        void goTo(MatchRun& run, const MatchDef& def, const SkeletonAsset& skel, const AssetDatabase& assets, i32 clip, f32 time)
        {
            const MatchSet::Clip& c = run.set->clips[static_cast<usize>(clip)];
            run.clip = clip;
            run.time = time;
            run.sinceJump = 0.0f;
            run.rate = 1.0f;
            ++run.jumps;
            const AnimClipAsset* a = assets.animClip(c.id);
            if (!a || run.poses < 2) return;
            thread_local Pose now, next;
            constexpr f32 kEps = 1.0f / 120.0f;
            samplePlace(skel, *a, time, now, nullptr);
            samplePlace(skel, *a, c.loops ? time + kEps : (std::min)(time + kEps, c.duration), next, nullptr);
            run.blend.start(run.last, run.prev, run.lastDt, now, next, kEps, def.settings.blend);
            const Vec3 v = c.travels || c.ground.lengthSq() > 0.0f ? run.set->speed[momentOf(c, time)] : Vec3{};
            run.carry = run.going - v;
            run.carryTurn = run.turning;
        }

        void search(MatchRun& run, const MatchDef& def, const SkeletonAsset& skel, const AssetDatabase& assets, const MatchWish& wish, bool led)
        {
            const MatchSet& set = *run.set;
            run.since = 0.0f;
            run.asked = wish;
            if (!motionMatchingEnabled())  // the going clip with the nearest speed, at the same place of the step
            {
                const f32 want = flat(led ? wish.speed : wish.now).length();
                i32 best = -1;
                f32 off = 1e30f;
                for (usize i = 0; i < set.clips.size(); ++i)
                    if (const f32 o = std::abs(set.clips[i].speed - want) + (static_cast<i32>(i) == run.clip ? -0.1f : 0.0f); set.clips[i].loops && o < off) { off = o; best = static_cast<i32>(i); }
                run.plain = true;
                if (best < 0) best = 0;
                if (best == run.clip) return;
                const f32 place = run.clip >= 0 ? std::fmod(run.time / set.clips[static_cast<usize>(run.clip)].duration, 1.0f) : 0.0f;
                goTo(run, def, skel, assets, best, place * set.clips[static_cast<usize>(best)].duration);
                return;
            }
            run.plain = false;
            const auto began = std::chrono::steady_clock::now();
            run.row.assign(set.width, 0.0f);
            const MatchSet::Clip* c = run.clip >= 0 ? &set.clips[static_cast<usize>(run.clip)] : nullptr;
            const u32 here = c ? momentOf(*c, run.time) : kInvalidIndex;
            if (c) std::copy_n(set.rows.data() + static_cast<usize>(here) * set.width, set.width, run.row.data());
            f32 path[kMatchPath];
            writeWishedPath(def.settings, led ? run.going : wish.now, wish, path);
            f32 stay = 1e30f;
            const bool ends = c && !c->loops && run.time >= c->duration - 1e-4f;
            for (u32 w = 0; w < kMatchPath; ++w) path[w] *= set.weight[w];
            if (c && !ends)
            {
                stay = 0.0f;
                for (u32 w = 0; w < kMatchPath; ++w) { const f32 d = path[w] - run.row[w]; stay += d * d; }
            }
            std::copy_n(path, kMatchPath, run.row.data());
            // To go on where it is costs no blend: another place has to be clearly better.
            const u32 near_ = c ? static_cast<u32>(0.2f / c->step) : 0;
            const u32 from = c ? (std::max)(here, c->first + near_) - near_ : 0, to = c ? (std::min)(here + near_ + 1, c->first + c->count) : 0;
            f32 cost = 0.0f;
            const u32 at = findMoment(set, run.row.data(), ends ? 0 : from, ends ? 0 : to, c != nullptr, cost);
            run.cost = (std::min)(cost, stay);
            g_searches.fetch_add(1, std::memory_order_relaxed);
            g_searchNs.fetch_add(static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count()), std::memory_order_relaxed);
            if (at == kInvalidIndex || cost + 0.15f >= stay * 0.9f) return;
            const u16 clip = set.clipOf[at];
            goTo(run, def, skel, assets, clip, static_cast<f32>(at - set.clips[clip].first) * set.clips[clip].step);
        }

        // Blends, turns and other speeds than those of the clip would make feet slide: one that stands in the clip is held where it was shown,
        // and goes back to the clip when it is lifted.
        void holdFeet(MatchRun& run, const SkeletonAsset& skel, const MatchWish& wish, u8 stands, f32 dt, Pose& pose)
        {
            const LegRig& rig = run.set->legs;
            const f32 most = 0.09f * rig.height;
            for (usize k = 0; k < (std::min)(rig.legs.size(), run.feet.size()); ++k)
            {
                const Leg& leg = rig.legs[k];
                MatchRun::Foot& f = run.feet[k];
                const i32 foot = leg.bones.back();
                const Vec3 p = placeOf(skel, pose, foot);
                if (dt <= 0.0f || !wish.stands || run.poses == 0) { f = { p, {}, false }; continue; }
                const Vec3 was = turned(f.at - wish.went, -wish.wentTurn);
                f.held = (stands >> k) & 1u;
                if (f.held)
                {
                    f.off = flat(was - p);
                    if (const f32 l = f.off.length(); l > most) f.off = f.off * (most / l);
                }
                else f.off = turned(f.off, -wish.wentTurn) * std::exp(-dt / 0.06f);
                f.at = p + f.off;
                if (f.off.lengthSq() < 1e-7f || leg.bones.size() < 3) continue;
                const i32 upper = leg.bones[leg.bones.size() - 3], middle = leg.bones[leg.bones.size() - 2];
                const auto turnOf = [&](i32 b) { Quat q = Quat::identity(); for (; b >= 0; b = skel.bones[static_cast<usize>(b)].parentIndex) q = pose.rotations[static_cast<usize>(b)] * q; return q; };
                const Quat before = turnOf(foot);
                const Vec3 hip = placeOf(skel, pose, upper), knee = placeOf(skel, pose, middle), line = (p - hip).normalized();
                Vec3 bend = (knee - hip) - line * Vec3::dot(knee - hip, line);
                if (bend.lengthSq() < 1e-8f) continue;
                (void)solveTwoBoneIK(skel, pose, upper, middle, foot, f.at, hip + bend.normalized() * leg.length + (f.at - hip) * 0.5f, 1.0f);
                const i32 above = skel.bones[static_cast<usize>(foot)].parentIndex;
                pose.rotations[static_cast<usize>(foot)] = (turnOf(above).conjugate() * before).normalized();
            }
        }

        bool ready(MatchRun& run, const MatchDef& def, const SkeletonAsset& skel, const AssetDatabase& assets)
        {
            if (!run.set || run.skeleton != skel.id || !upToDate(*run.set, assets))
            {
                run.set = setFor(skel, assets, def);
                run.skeleton = skel.id;
                run.restart();
            }
            return !run.set->clips.empty();
        }
    }

    void peekMatch(MatchRun& run, const MatchDef& def, const SkeletonAsset& skel, const AssetDatabase& assets, const MatchWish& wish, f32 ahead, Pose& out)
    {
        if (!ready(run, def, skel, assets)) { out.setRestPose(skel); return; }
        if (run.clip < 0) search(run, def, skel, assets, wish, def.settings.moves && wish.free);
        const AnimClipAsset* a = clipOf(run, assets);
        if (!a) { out.setRestPose(skel); return; }
        samplePlace(skel, *a, a->looping ? run.time + ahead : (std::min)(run.time + ahead, a->duration), out, nullptr);
    }

    void playMatch(MatchRun& run, const MatchDef& def, const SkeletonAsset& skel, const AssetDatabase& assets, const MatchWish& wish,
                   f32 dt, Pose& out, RootMotionDelta* moved)
    {
        const auto began = std::chrono::steady_clock::now();
        if (moved) moved->reset();
        if (!ready(run, def, skel, assets)) { out.setRestPose(skel); return; }
        const MatchSettings& s = def.settings;
        const bool on = motionMatchingEnabled(), led = s.moves && wish.free && on;
        run.led = led;
        if (wish.speed.lengthSq() > 0.25f && std::abs(wish.turn) < 0.2f && Vec3::dot(wish.speed.normalized(), run.set->front) < -0.8f && (run.wrong += dt) > 1.0f && run.wrong - dt <= 1.0f)
            ACH_LOG_WARN("Anim", "Motion matching: the clips of '{}' go the other way than its character looks. Turn the mesh by 180 degrees inside the character.", skel.name);
        run.since += dt;
        run.sinceJump += dt;
        const bool ends = run.clip >= 0 && !run.set->clips[static_cast<usize>(run.clip)].loops && run.time >= run.set->clips[static_cast<usize>(run.clip)].duration - 1e-4f;
        const bool news = run.since > 0.03f && ((wish.speed - run.asked.speed).lengthSq() > 0.36f || std::abs(std::remainder(wish.turn - run.asked.turn, kTwoPi)) > 0.6f);
        if (run.clip < 0 || (dt > 0.0f && (ends || news || (run.since >= s.every && run.sinceJump >= (std::min)(s.blend, 0.2f)) || run.plain == on))) search(run, def, skel, assets, wish, led);
        const AnimClipAsset* a = clipOf(run, assets);
        if (!a) { out.setRestPose(skel); return; }
        const MatchSet::Clip& c = run.set->clips[static_cast<usize>(run.clip)];
        const u32 moment = momentOf(c, run.time);

        // A little faster or slower, for speeds between two clips
        f32 pace = 1.0f;
        const f32 want = flat(led ? wish.speed : wish.now).length();
        if (c.loops && c.speed > 0.3f && want > 0.3f) pace = std::clamp(want / c.speed, on ? 0.85f : 0.5f, on ? 1.2f : 2.0f);
        run.rate += (pace - run.rate) * (1.0f - std::exp(-dt / 0.15f));

        run.before = run.time;
        run.time += dt * run.rate;
        if (!c.loops) run.time = (std::min)(run.time, c.duration);
        samplePlace(skel, *a, run.time, out, &run.cursor);

        // Its way: that of the clip, what is left of the speed before a blend, and a turn to go exactly where it is wanted
        if (dt > 0.0f)
        {
            RootMotionDelta d{};
            if (c.travels) d = extractRootMotion(skel, *a, run.before, run.time, &run.cursor);
            else d.translation = c.ground * (run.time - run.before);
            const f32 left = std::exp(-run.sinceJump / 0.08f);
            const f32 its = yawOf(d.rotation) / dt;
            Vec3 speed = flat(d.translation) / dt + run.carry * left;
            f32 turning = its + (run.carryTurn - its) * left;
            if (led)
            {
                const f32 pacing = (std::min)(speed.length() * 2.0f + std::abs(its) * 0.7f, 1.0f);  // feet that stand do not turn on the spot
                const f32 missing = std::remainder(wish.turn - run.set->restTurn[moment], kTwoPi);
                turning += std::clamp(missing / 0.25f, -s.steer * kDegToRad, s.steer * kDegToRad) * pacing;
                if (moved)
                {
                    moved->translation = turned(speed, turning * dt * 0.5f) * dt;
                    moved->translation.y = a->rootMotionY ? d.translation.y : 0.0f;
                    moved->rotation = Quat::fromAxisAngle({ 0, 1, 0 }, turning * dt);
                    moved->valid = true;
                }
            }
            run.going = speed;
            run.turning = turning;
        }
        if (c.loops && run.time > c.duration * 4.0f) { const f32 whole = std::floor(run.time / c.duration) * c.duration; run.time -= whole; run.before -= whole; }

        if (run.blend.active)
        {
            if (inertialBlendingEnabled()) run.blend.apply(dt, out);
            else run.blend.reset();
        }
        thread_local Pose raw;  // blends go on from the pose before feet are held
        raw = out;
        if (on && s.hold) holdFeet(run, skel, wish, run.set->stands[momentOf(c, run.time)], dt, out);
        if (dt > 0.0f || run.poses == 0)
        {
            std::swap(run.prev, run.last);
            std::swap(run.last, raw);
            run.lastDt = dt;
            run.poses = (std::min)(run.poses + 1, 2u);
        }
        g_plays.fetch_add(1, std::memory_order_relaxed);
        g_playNs.fetch_add(static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count()), std::memory_order_relaxed);
    }
}
