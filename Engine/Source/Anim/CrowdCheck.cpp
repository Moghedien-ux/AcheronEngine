// T26.12: self-test of the crowds (Anim/Crowd.h)
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/Crowd.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <format>
#include <memory>

namespace acheron::anim
{
    using namespace world;

    std::string checkCrowds(content::AssetDatabase& assets)
    {
        const CrowdSettings before = crowdSettings();
        const CrowdStats statsBefore = crowdStats();
        struct Restore { const CrowdSettings& s; const CrowdStats& t; ~Restore() { crowdSettings() = s; crowdStats() = t; } } restore{ before, statsBefore };
        crowdSettings() = {};
        constexpr f32 dt = 1.0f / 60.0f;
        const CrowdView view = crowdView({}, { 0, 0, 1 }, 60.0f, 1715.0f, 965.0f);

        // ---- the plan on its own ----
        {
            std::vector<CrowdMember> m(6);
            const f64 away[6] = { 3, 12, 30, 60, 12, 12 };
            for (u32 i = 0; i < 6; ++i) m[i].position = { 0, 0, away[i] };
            m[4].whole = true;
            m[5].position = { 0, 0, -12 };  // behind the camera
            for (CrowdMember& x : m) measureCrowd(x, { &view, 1 });
            if (planCrowd(m, dt, crowdSettings()) != 1.0f) return "a plan for six is stretched";
            if (m[0].pose != 0.0f) return std::format("one at 3 m waits {:.3f} s", m[0].pose);
            if (!(m[1].pose > 0.0f && m[2].pose > m[1].pose && m[3].pose > m[2].pose && m[5].pose > m[1].pose)) return "farther away is not less often";
            if (m[4].pose != 0.0f) return "one that needs every pose does not get it";
            if (!(m[3].show > 0.0f) || m[1].show > 0.0f) return "held in the wrong place";
            // More than there may be
            std::vector<CrowdMember> many(3000);
            for (u32 i = 0; i < many.size(); ++i) { many[i].position = { (i % 60) * 1.0 - 30.0, 0, 8.0 + (i / 60) * 1.0 }; measureCrowd(many[i], { &view, 1 }); }
            const f32 stretch = planCrowd(many, dt, crowdSettings());
            f32 poses = 0.0f;
            for (const CrowdMember& x : many) poses += x.pose > 0.0f ? dt / x.pose : 1.0f;
            if (stretch <= 1.0f || poses > crowdSettings().poses * 1.1f) return std::format("{:.0f} poses a frame for 3000, stretched {:.2f}", poses, stretch);
            // Who follows
            for (CrowdMember& x : many) x.alike = 1 + (&x - many.data()) % 7;
            (void)planCrowd(many, dt, crowdSettings());
            u32 follow = 0;
            for (u32 i = 0; i < many.size(); ++i)
            {
                if (many[i].follows < 0) continue;
                ++follow;
                const CrowdMember& leader = many[static_cast<u32>(many[i].follows)];
                if (many[i].follows >= static_cast<i32>(i) || leader.follows >= 0 || leader.alike != many[i].alike) return "one follows the wrong one";
                if (many[i].pixels > crowdSettings().shared || leader.nearer * leader.scale < many[i].scale * 0.999f) return "a pose is shared too close";
            }
            if (follow < 100) return "nobody follows";
        }

        const BuiltinCharacterIds ids = registerBuiltinCharacter(assets);
        const u64 graph = ensureMannequinLocomotionGraph(assets);
        const auto body = [&](Scene& scene, const DVec3& at) {
            const ecs::EntityId e = scene.createEntity("Walker");
            auto& sk = scene.registry().emplace<SkinnedMeshComponent>(e);
            sk.skeleton.id = ids.skeletonId;
            sk.animGraph.id = graph;
            scene.registry().emplace<MeshRendererComponent>(e).mesh.id = ids.meshId;
            scene.transform(e).position = at;
            return e; };

        // ---- what is seen against what would be right: the same pose, a moment late ----
        std::string report;
        for (const f64 away : { 4.0, 12.0, 30.0, 60.0 })
        {
            Scene real, crowd;
            const ecs::EntityId a = body(real, { 0, 0, away }), b = body(crowd, { 0, 0, away });
            real.updateTransforms();
            crowd.updateTransforms();
            std::vector<std::vector<Vec3>> was;
            f32 worst = 0.0f;
            u32 poses = 0;
            for (u32 i = 0; i < 300; ++i)
            {
                updateSceneAnimations(real, assets, dt, true);
                updateSceneAnimations(crowd, assets, dt, true, nullptr, true, nullptr, nullptr, { &view, 1 });
                was.push_back(real.registry().get<SkinnedMeshComponent>(a).boneModelPositions);
                if (i < 60) continue;
                poses += crowdStats().posed;
                const auto& shown = crowd.registry().get<SkinnedMeshComponent>(b).boneModelPositions;
                f32 best = 1e9f;
                for (u32 late = 0; late < 24; ++late)
                {
                    const auto& then = was[was.size() - 1 - late];
                    f32 off = 0.0f;
                    for (usize k = 0; k < (std::min)(then.size(), shown.size()); ++k) off = (std::max)(off, (then[k] - shown[k]).length());
                    best = (std::min)(best, off);
                }
                worst = (std::max)(worst, best * view.pixels / static_cast<f32>(away));
            }
            report += std::format("{}{:.0f} m: {} poses in 240 frames, {:.2f} px off", report.empty() ? "" : ", ", away, poses, worst);
            if (worst > 1.0f) return report + ": more than one can see";
            if (away > 20.0 && poses > 90) return report + ": hardly less often";
        }

        // ---- sharing: far away, back again, and one that its game asks for something ----
        Scene scene;
        std::vector<ecs::EntityId> all;
        for (u32 i = 0; i < 60; ++i) all.push_back(body(scene, { (i % 12) * 1.5 - 9.0, 0, 85.0 + (i / 12) * 1.5 }));
        scene.updateTransforms();
        DVec3 eye{};
        const auto frame = [&] {
            const CrowdView from = crowdView(eye, { 0, 0, 1 }, 60.0f, 1715.0f, 965.0f);
            updateSceneAnimations(scene, assets, dt, true, nullptr, true, nullptr, nullptr, { &from, 1 });
        };
        for (u32 i = 0; i < 120; ++i) frame();
        const u32 shared = crowdStats().shared;
        if (shared < 50) return std::format("{} of 60 share a pose", shared);
        const auto mesh = [&](ecs::EntityId e) -> SkinnedMeshComponent& { return scene.registry().get<SkinnedMeshComponent>(e); };
        ecs::EntityId one = ecs::kNullEntity;
        for (const ecs::EntityId e : all) if (mesh(e).poseFrom != ecs::kNullEntity) one = e;
        mesh(one).pendingGraphParams.emplace_back("wave", 1.0f);
        u32 until = 0;
        while (until < 60 && mesh(one).currentState == 0) { frame(); ++until; }
        if (mesh(one).currentState == 0) return "one that shares a pose does not hear its game";
        if (until > 20) return std::format("it takes {} frames to hear its game", until);
        if (mesh(one).poseFrom != ecs::kNullEntity) return "it still shares a pose while it waves";
        eye = { 0, 0, 70.0 };
        std::vector<std::vector<Vec3>> last;
        for (const ecs::EntityId e : all) last.push_back(poseShown(scene, mesh(e)).boneModelPositions);
        f32 jump = 0.0f;
        for (u32 i = 0; i < 40; ++i)
        {
            frame();
            for (usize k = 0; k < all.size(); ++k)
            {
                const auto& now = poseShown(scene, mesh(all[k])).boneModelPositions;
                for (usize j = 0; j < now.size(); ++j) jump = (std::max)(jump, (now[j] - last[k][j]).length());
                last[k] = now;
            }
        }
        if (crowdStats().shared != 0) return "they share a pose close by";
        if (jump > 0.2f) return std::format("a limb jumps {:.2f} m when it comes near", jump);
        ACH_LOG_INFO("Anim", "T26.12: {} | {} of 60 share a pose far away, one hears its game after {} frames, nothing moves more than {:.3f} m a frame when they come near", report, shared, until, jump);
        return {};
    }
}
