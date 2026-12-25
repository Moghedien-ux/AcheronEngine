// T26.11: self-test of motion matching: one person with the clips of Content/Valley/People/Walker.gltf is told where to go.
#include <Acheron/Anim/MotionMatch.h>
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Anim/BodyPlacement.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>

namespace acheron::anim
{
    using namespace content;

    namespace
    {
        constexpr const char* kPerson = "Content/Valley/People/Walker.gltf";
        constexpr f32 kDt = 1.0f / 60.0f;

        Vec3 bonePlace(const SkeletonAsset& skel, const Pose& pose, i32 bone)
        {
            Vec3 at{};
            for (i32 b = bone; b >= 0; b = skel.bones[static_cast<usize>(b)].parentIndex)
                at = pose.positions[static_cast<usize>(b)] + pose.rotations[static_cast<usize>(b)].rotate(at);
            return at;
        }
        Vec3 yawed(const Vec3& v, f32 yaw) { return Quat::fromAxisAngle({ 0, 1, 0 }, yaw).rotate(v); }

        struct Walk  // a character without a world around it
        {
            const SkeletonAsset& skel;
            const AssetDatabase& assets;
            const MatchDef& def;
            MatchRun run;
            Pose pose, before;
            LegRig legs;
            Vec3 at{}, speed{}, wasAt{};
            f32 wasYaw{ 0.0f };
            f32 yaw{ 0.0f }, slid{ 0.0f }, stood{ 0.0f }, worst{ 0.0f };  // m feet slid while they stood, s they stood, m/s
            std::vector<Vec3> feet;
            std::string told;

            void step(const Vec3& want)
            {
                MatchWish wish{};
                wish.speed = yawed(want, -yaw - kPi);
                wish.now   = yawed(speed, -yaw - kPi);
                wish.turn  = want.lengthSq() > 0.01f ? std::remainder(std::atan2(want.x, want.z) - yaw, kTwoPi) : 0.0f;
                wish.free  = wish.stands = true;
                wish.went = yawed(at - wasAt, -wasYaw - kPi);
                wish.wentTurn = yaw - wasYaw;
                wasAt = at; wasYaw = yaw;
                const i32 clip = run.clip;
                RootMotionDelta moved{};
                playMatch(run, def, skel, assets, wish, kDt, pose, &moved);
                if (run.clip != clip) told += std::format(" {}@{:.2f}", assets.animClip(run.set->clips[static_cast<usize>(run.clip)].id)->name, run.time);
                const Vec3 shownAt = at;
                const f32 shownYaw = yaw;
                if (moved.valid)
                {
                    speed = yawed(moved.translation, yaw + kPi) / kDt;  // imported people look along -z
                    at += yawed(moved.translation, yaw + kPi);
                    const Vec3 ahead = moved.rotation.rotate({ 0, 0, 1 });
                    yaw += std::atan2(ahead.x, ahead.z);
                }
                else  // a controller moves it
                {
                    speed += (want - speed) * (std::min)(8.0f * kDt, 1.0f);
                    at += speed * kDt;
                    yaw += std::clamp(wish.turn, -6.0f * kDt, 6.0f * kDt);
                }
                std::vector<Vec3> now;
                for (const Leg& l : legs.legs) now.push_back(shownAt + yawed(bonePlace(skel, pose, l.bones.back()), shownYaw + kPi));
                if (!feet.empty() && now.size() > 1)
                {
                    // Feet that stand in the clip
                    const MatchSet::Clip& c = run.set->clips[static_cast<usize>(run.clip)];
                    const u32 m = c.first + static_cast<u32>(std::fmod(run.time, c.duration) / c.step) % c.count;
                    for (usize i = 0; i < now.size(); ++i)
                    {
                        const u32 w = kMatchPath + 3 + static_cast<u32>(i) * 6 + 3;
                        const f32* row = run.set->rows.data() + static_cast<usize>(m) * run.set->width;
                        const f32 vx = row[w] / run.set->weight[w], vz = row[w + 2] / run.set->weight[w + 2], vy = row[w + 1] / run.set->weight[w + 1];
                        if (vx * vx + vy * vy + vz * vz > 0.09f) continue;
                        const Vec3 way{ now[i].x - feet[i].x, 0.0f, now[i].z - feet[i].z };
                        slid += way.length(); stood += kDt; worst = (std::max)(worst, way.length() / kDt);
                    }
                }
                feet = std::move(now);
            }
        };
    }

    std::string checkMotionMatch(AssetDatabase& assets)
    {
        const std::string file = std::filesystem::exists(kPerson) ? kPerson : std::string("../") + kPerson;
        if (!std::filesystem::exists(file)) return {};  // a build without the samples
        const ImportedScene in = assets.importGltf(kPerson);
        const std::string first = std::string(kPerson) + "#anim0";
        if (!assets.animClip(AssetDatabase::idFromPath(first))) return std::format("{} brought no clips: {}", kPerson, in.name);
        const SkeletonAsset* skel = assets.skeleton(AssetDatabase::idFromPath(std::string(kPerson) + "#skin0"));
        if (!skel) return "the person has no skeleton";
        MatchDef def;
        for (u32 i = 0; i < 64; ++i) if (const u64 id = AssetDatabase::idFromPath(std::format("{}#anim{}", kPerson, i)); assets.animClip(id)) def.clips.push_back(id);
        const auto set = buildMatchSet(*skel, assets, def);
        if (set->skipped || set->clips.size() < 20 || set->moments < 800) return std::format("{} clips and {} moments, {} left out", set->clips.size(), set->moments, set->skipped);
        const LegRig legs = findLegs(*skel, {});
        if (legs.legs.size() != 2) return std::format("{} legs", legs.legs.size());

        // The nearest moment to each moment is itself; the bounds leave nothing out.
        for (u32 m = 0; m < set->moments; m += 37)
        {
            f32 cost = 0.0f, plain = 1e30f;
            const f32* row = set->rows.data() + static_cast<usize>(m) * set->width;
            (void)findMoment(*set, row, m > 5 ? m - 5 : 0, m + 6, true, cost);
            for (u32 o = 0; o < set->moments; ++o)
            {
                if (!set->target[o] || (o + 5 >= m && o < m + 6)) continue;
                f32 sum = 0.0f;
                for (u32 w = 0; w < set->width; ++w) { const f32 d = set->rows[static_cast<usize>(o) * set->width + w] - row[w]; sum += d * d; }
                plain = (std::min)(plain, sum);
            }
            if (std::abs(cost - plain) > 1e-3f + plain * 1e-3f) return std::format("moment {}: the search found {:.4f}, there is {:.4f}", m, cost, plain);
        }

        std::string said;
        f32 slid[2]{}, stood[2]{};
        const MatchStats began = matchStats();
        for (const bool moves : { true, false })
        {
            def.settings.moves = moves;
            def.settings.reach = moves ? 0.3f : 0.2f;
            Walk w{ *skel, assets, def, {}, {}, {}, legs };
            struct Leg_ { const char* name; Vec3 want; f32 seconds; };
            const Leg_ way[] = { { "stand", {}, 1.0f }, { "walk", { 0, 0, 1.4f }, 3.0f }, { "right", { 1.4f, 0, 0 }, 3.0f }, { "stop", {}, 2.0f }, { "back", { -1.4f, 0, 0 }, 3.0f },
                                 { "run", { -2.8f, 0, 0 }, 3.0f }, { "slant", { -2.0f, 0, 2.0f }, 3.0f }, { "stop", {}, 2.5f } };
            for (const Leg_& l : way)
            {
                w.told.clear(); w.slid = w.stood = w.worst = 0.0f;
                const Vec3 from = w.at;
                f32 there = -1.0f;
                const u32 steps = static_cast<u32>(l.seconds / kDt);
                for (u32 i = 0; i < steps; ++i)
                {
                    w.step(l.want);
                    if (there < 0.0f && (w.speed - l.want).length() < 0.35f) there = static_cast<f32>(i) * kDt;
                }
                const f32 off = l.want.lengthSq() > 0.01f ? std::abs(std::remainder(std::atan2(l.want.x, l.want.z) - w.yaw, kTwoPi)) : 0.0f;
                ACH_LOG_DEBUG("Match", "{} {}: there after {:.2f} s, {:.2f} m, {:.2f} m/s, off {:.0f} deg, standing feet slide {:.3f} m/s (worst {:.2f}), {} jumps:{}", moves ? "led" : "follows", l.name, there, (w.at - from).length(), w.speed.length(),
                    off * 57.3f, w.slid / (std::max)(w.stood, 1e-3f), w.worst, w.run.jumps, w.told);
                slid[moves] += w.slid; stood[moves] += w.stood;
                const std::string how = std::format("{} {}:{}", moves ? "led by clips," : "followed by clips,", l.name, w.told);
                if (there < 0.0f || there > 1.6f) return std::format("{} at the wished speed after {:.2f} s", how, there);
                if ((w.speed - l.want).length() > 0.45f) return std::format("{} {:.2f} m/s off at the end", how, (w.speed - l.want).length());
                if (off > 0.12f) return std::format("{} looks {:.0f} degrees off", how, off * 57.3f);
                if (moves) said += std::format("{}{} {:.2f} s", said.empty() ? "" : ", ", l.name, there);
            }
        }
        const MatchStats now = matchStats();
        const f64 play = (now.playMs - began.playMs) / static_cast<f64>(now.plays - began.plays), search = (now.searchMs - began.searchMs) / static_cast<f64>(now.searches - began.searches);
        const f32 led = slid[1] / stood[1], follows = slid[0] / stood[0];
        ACH_LOG_INFO("SelfTest", "T26.11: {} clips, {} moments in {:.1f} ms; there after: {}; standing feet slide {:.3f} m/s led by clips, {:.3f} m/s led by a controller; {:.4f} ms a frame with pose and feet, {:.4f} ms a search",
            set->clips.size(), set->moments, set->buildMs, said, led, follows, play, search);
        if (led > 0.12f || follows > 0.3f) return std::format("standing feet slide {:.2f} and {:.2f} m/s", led, follows);
        if (play > 0.1) return std::format("{:.3f} ms a frame", play);

        // As a state of a graph: written, read and compiled again it is the same.
        AnimGraphDoc doc = makeStarterAnimGraph("Match");
        AnimGraphStateDef& st = doc.layers[0].states[0];
        st.kind = AnimStateKind::Match;
        for (const u64 id : def.clips) st.matchClips.push_back(assets.pathOf(id));
        st.match.steer = 90.0f; st.match.moves = false; st.match.feet = { "Bip01 L Foot", "Bip01 R Foot" };
        AnimGraphDoc back;
        std::string error;
        if (!readAnimGraph(writeAnimGraph(doc), back, error)) return error;
        const AnimGraphStateDef& got = back.layers[0].states[0];
        if (got.kind != AnimStateKind::Match || got.matchClips != st.matchClips || got.match.steer != 90.0f || got.match.moves || got.match.feet != st.match.feet) return "a graph file loses what the state is told";
        const auto compiled = compileAnimGraph(back, assets, error);
        if (!compiled) return error;
        AnimGraphPlayer player;
        player.bind(1, 1, compiled);
        player.wish.speed = player.wish.now = { 0, 0, -1.4f };
        Pose pose;
        for (u32 i = 0; i < 60; ++i) player.evaluate(kDt, *skel, assets, true, pose);
        const MatchRun* run = player.layers[0].matches.empty() ? nullptr : player.layers[0].matches[0].get();
        if (!run || run->clip < 0 || std::abs(run->set->clips[static_cast<usize>(run->clip)].speed - 1.4f) > 0.2f) return "a graph does not walk";
        setMotionMatchingEnabled(false);
        for (u32 i = 0; i < 30; ++i) player.evaluate(kDt, *skel, assets, true, pose);
        const bool plain = run->plain && run->set->clips[static_cast<usize>(run->clip)].loops && !player.led;
        setMotionMatchingEnabled(true);
        return plain ? std::string{} : "switched off it does not play a going clip";
    }
}
