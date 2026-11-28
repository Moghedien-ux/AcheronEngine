#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Physics/PhysicsWorld.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace acheron
{
    // Register built-in base & standard classes into ClassRegistry
    ACH_REGISTER_CLASS(Vessel,              AcheronObject,  Vessel)
    ACH_REGISTER_CLASS(Avatar,              Vessel,         Avatar)
    ACH_REGISTER_CLASS(RealmDirective,      AcheronObject,  RealmDirective)
    ACH_REGISTER_CLASS(FreeRoamDirective,   RealmDirective, RealmDirective)
    ACH_REGISTER_CLASS(ArenaTrialDirective, RealmDirective, RealmDirective)
    ACH_REGISTER_CLASS(DemolitionDirective, RealmDirective, RealmDirective)

    ecs::TransformComponent* Vessel::getTransform(GameplayContext& ctx) const
    {
        return (ctx.scene && m_entity.isValid()) ? ctx.scene->registry().tryGet<ecs::TransformComponent>(m_entity) : nullptr;
    }

    ecs::RigidBodyComponent* Vessel::getRigidBody(GameplayContext& ctx) const
    {
        return (ctx.scene && m_entity.isValid()) ? ctx.scene->registry().tryGet<ecs::RigidBodyComponent>(m_entity) : nullptr;
    }

    ecs::MeshRendererComponent* Vessel::getMeshRenderer(GameplayContext& ctx) const
    {
        return (ctx.scene && m_entity.isValid()) ? ctx.scene->registry().tryGet<ecs::MeshRendererComponent>(m_entity) : nullptr;
    }

    // =========================================================================
    // Avatar — Playable Character Base Class
    // =========================================================================
    void Avatar::onSpawn(GameplayContext& ctx)
    {
        if (const auto* tr = getTransform(ctx))
        {
            const Vec3 euler = tr->rotation.toEulerRadians();
            m_facingYaw = euler.y;
            m_camYaw    = euler.y;
        }
        m_verticalVel = 0.0f;
        m_grounded    = true;
        m_jumpsRemaining = 1;
    }

    Vec3 Avatar::lookDirection() const noexcept
    {
        const f32 cp = std::cos(m_camPitch);
        return Vec3{ std::sin(m_camYaw) * cp, std::sin(m_camPitch), std::cos(m_camYaw) * cp }.normalized();
    }

    void Avatar::onJump(GameplayContext& ctx)
    {
        m_verticalVel = jumpVelocity;
        m_grounded    = false;
        m_coyoteTimer = 0.0f;
        if (ctx.audio) ctx.audio->playEffect(SoundEffect::JumpImpulse, 0.55f);
    }

    void Avatar::onPrimaryAction(GameplayContext& ctx)
    {
        if (!ctx.launchOrb) return;
        const auto* tr = getTransform(ctx);
        if (!tr) return;
        const Vec3 dir = lookDirection();
        const Vec3 muzzle = tr->position + Vec3{ 0.0f, 1.45f, 0.0f } + dir * 1.1f;
        ctx.launchOrb(muzzle, dir);
    }

    void Avatar::onTick(GameplayContext& ctx, f32 dt)
    {
        auto* tr = getTransform(ctx);
        if (!tr || !ctx.input) return;

        // Mouse look while RMB held (or always when not interacting with UI)
        if (!ctx.inputCapturedByUi && ctx.input->isMouseDown(MouseButton::Right))
        {
            const Vec2 md = ctx.input->mouseDelta();
            m_camYaw   += md.x * 0.0032f;
            m_camPitch  = std::clamp(m_camPitch - md.y * 0.0032f, -1.15f, 0.85f);
        }

        if (!ctx.inputCapturedByUi && ctx.input->isKeyPressed('V'))
        {
            firstPerson = !firstPerson;
            if (ctx.postBanner) ctx.postBanner(firstPerson ? "Camera: First-Person View" : "Camera: Third-Person Rig");
        }

        // Compute planar move input relative to camera yaw
        Vec3 fwd{ std::sin(m_camYaw), 0.0f, std::cos(m_camYaw) };
        Vec3 rgt{ std::cos(m_camYaw), 0.0f, -std::sin(m_camYaw) };
        Vec3 moveDir{ 0.0f };
        bool sprinting = false;

        if (!ctx.inputCapturedByUi)
        {
            if (ctx.input->isKeyDown('W')) moveDir += fwd;
            if (ctx.input->isKeyDown('S')) moveDir -= fwd;
            if (ctx.input->isKeyDown('D')) moveDir += rgt;
            if (ctx.input->isKeyDown('A')) moveDir -= rgt;
            sprinting = ctx.input->isKeyDown(VK_SHIFT);
        }

        const f32 targetSpd = sprinting ? sprintSpeed : walkSpeed;
        if (moveDir.lengthSq() > 1e-4f)
        {
            moveDir = moveDir.normalized();
            tr->position += moveDir * (targetSpd * dt);
            m_planarSpeed = targetSpd;

            // Smoothly rotate avatar toward travel direction (or camera yaw in first-person)
            const f32 desiredYaw = firstPerson ? m_camYaw : std::atan2(moveDir.x, moveDir.z);
            f32 diff = desiredYaw - m_facingYaw;
            while (diff >  kPi) diff -= kTwoPi;
            while (diff < -kPi) diff += kTwoPi;
            m_facingYaw += diff * std::clamp(dt * 12.0f, 0.0f, 1.0f);
            tr->rotation = Quat::fromAxisAngle(Vec3::unitY(), m_facingYaw);
        }
        else
        {
            m_planarSpeed = 0.0f;
            if (firstPerson)
            {
                m_facingYaw = m_camYaw;
                tr->rotation = Quat::fromAxisAngle(Vec3::unitY(), m_facingYaw);
            }
        }

        // Ground height query (sculpted heightfield landscape + ground plane + downward raycast against platforms)
        f32 floorY = ctx.scene->sampleGroundHeight(tr->position.x, tr->position.z);
        if (ctx.physics && ctx.assets)
        {
            const Ray downRay{ tr->position + Vec3{ 0.0f, 0.85f, 0.0f }, { 0.0f, -1.0f, 0.0f } };
            const auto hit = PhysicsWorld::raycast(*ctx.scene, *ctx.assets, downRay, m_entity);
            if (hit.hit && hit.distance <= 1.25f)
            {
                floorY = (std::max)(floorY, hit.point.y);
            }
        }

        // Gravity & Jump (with Coyote Time)
        if (m_grounded) m_coyoteTimer = 0.14f;
        else m_coyoteTimer = (std::max)(0.0f, m_coyoteTimer - dt);

        if (!ctx.inputCapturedByUi && ctx.input->isKeyPressed(VK_SPACE))
        {
            if (m_grounded || m_coyoteTimer > 0.0f || m_jumpsRemaining > 0)
            {
                if (!m_grounded && m_coyoteTimer <= 0.0f) --m_jumpsRemaining;
                onJump(ctx);
            }
        }

        const f32 gravY = ctx.scene->environment().gravity.y;
        m_verticalVel += gravY * dt;
        tr->position.y += m_verticalVel * dt;

        if (tr->position.y <= floorY)
        {
            tr->position.y = floorY;
            if (m_verticalVel < -3.5f && ctx.audio)
            {
                ctx.audio->playEffect(SoundEffect::CollisionLight, 0.35f, 1.1f);
            }
            m_verticalVel = 0.0f;
            m_grounded    = true;
            m_jumpsRemaining = 1;
        }
        else if (tr->position.y > floorY + 0.08f)
        {
            m_grounded = false;
        }

        // Primary action on F or G
        if (!ctx.inputCapturedByUi && ctx.input->isKeyPressed('G'))
        {
            onPrimaryAction(ctx);
        }

        // Drive Skeletal Animation State Machine automatically!
        if (auto* anim = ctx.scene->registry().tryGet<ecs::AnimatorComponent>(m_entity))
        {
            anim->stateMachine.moveSpeed  = m_planarSpeed;
            anim->stateMachine.isGrounded = m_grounded;
            const std::string targetClip  = anim->stateMachine.evaluateTargetClip(dt);
            anim->playClip(targetClip, targetClip == "Attack" || targetClip == "Dash" ? 0.08f : 0.16f);
        }
    }

    RenderCameraData Avatar::computeCameraData(const Scene& scene, Extent2u viewport) const
    {
        RenderCameraData cam{};
        const auto* tr = scene.registry().tryGet<ecs::TransformComponent>(m_entity);
        if (!tr) return cam;

        const Vec3 dir = lookDirection();
        const Vec3 headPos = tr->worldPosition + Vec3{ 0.0f, cameraHeight, 0.0f };

        if (firstPerson)
        {
            cam.position = headPos + dir * 0.22f;
            cam.forward  = dir;
        }
        else
        {
            cam.position = headPos - dir * cameraDistance;
            const f32 minY = scene.sampleGroundHeight(cam.position.x, cam.position.z) + 0.55f;
            if (cam.position.y < minY) cam.position.y = minY;
            cam.forward = (headPos - cam.position).normalized();
        }

        cam.view = Mat4::lookAtLH(cam.position, cam.position + cam.forward, Vec3::unitY());
        cam.proj = Mat4::perspectiveLH(62.0f * kDegToRad, viewport.aspect(), 0.1f, 500.0f);
        return cam;
    }

    // =========================================================================
    // RealmDirectives (Match / World Rules)
    // =========================================================================
    void RealmDirective::onRealmBegin(GameplayContext& /*ctx*/)
    {
        m_hud = RealmHudState{};
        m_hud.directiveTitle = className();
        m_hud.targetScore    = targetScore;
        m_hud.timeRemaining  = timeLimitSeconds;
        m_hud.showTimer      = (timeLimitSeconds > 0.0f);
        m_hud.showScore      = (targetScore > 0);
    }

    void RealmDirective::onRealmTick(GameplayContext& /*ctx*/, f32 dt)
    {
        if (m_hud.bannerTimer > 0.0f) m_hud.bannerTimer = (std::max)(0.0f, m_hud.bannerTimer - dt);
        if (m_hud.showTimer && !m_hud.completed && m_hud.timeRemaining > 0.0f)
        {
            m_hud.timeRemaining = (std::max)(0.0f, m_hud.timeRemaining - dt);
            if (m_hud.timeRemaining <= 0.0f)
            {
                m_hud.completed = true;
                postBanner("Time Expired! Press Stop to Reset.", 6.0f);
            }
        }
    }

    void RealmDirective::onScoreAdded(GameplayContext& ctx, i32 delta)
    {
        m_hud.score += delta;
        if (m_hud.showScore && !m_hud.completed && m_hud.score >= m_hud.targetScore)
        {
            m_hud.completed = true;
            postBanner("DIRECTIVE COMPLETE! Victory Achieved!", 6.0f);
            if (ctx.audio) ctx.audio->playEffect(SoundEffect::JumpImpulse, 0.8f, 1.35f);
        }
    }

    void RealmDirective::postBanner(const std::string& text, f32 duration)
    {
        m_hud.bannerText  = text;
        m_hud.bannerTimer = duration;
    }

    void FreeRoamDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Free Roam Directive";
        m_hud.objectiveText  = "WASD: Move | Shift: Sprint | Space: Jump (x2) | RMB: Orbit | V: 1st/3rd Cam | G: Fire Orb | H: Wave";
        postBanner("Sentinel Avatar Active — Explore the Arena!", 3.2f);
    }

    void ArenaTrialDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Arena Relic Trial";
        m_hud.objectiveText  = "Collect glowing Relic Orbs around the arena before time runs out!";
        postBanner("ARENA TRIAL STARTED — Collect All Relics!", 3.5f);
    }

    void ArenaTrialDirective::onRealmTick(GameplayContext& ctx, f32 dt)
    {
        RealmDirective::onRealmTick(ctx, dt);
    }

    void DemolitionDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Kinetic Demolition Directive";
        m_hud.objectiveText  = "RMB+WASD: Fly | Press G to Fire Heavy Kinetic Spheres!";
        postBanner("DEMOLITION LIVE — Topple the Structure!", 3.0f);
    }

    // =========================================================================
    // ClassForge — Generates real C++23 derived class .h and .cpp files!
    // =========================================================================
    Result<std::pair<std::string, std::string>> ClassForge::generateClassFiles(
        const std::string& outputDir,
        const std::string& className,
        const std::string& baseClassName,
        ClassCategory category,
        const std::vector<ForgePropertySpec>& props)
    {
        if (className.empty() || !std::isalpha(static_cast<unsigned char>(className[0])))
        {
            return std::unexpected("Class name must start with an alphabetic character.");
        }
        for (char c : className)
        {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
                return std::unexpected("Class name may only contain letters, digits, and underscores.");
        }

        namespace fs = std::filesystem;
        std::error_code ec;
        fs::create_directories(outputDir, ec);

        const std::string catStr = (category == ClassCategory::Avatar) ? "Avatar"
                                 : (category == ClassCategory::RealmDirective) ? "RealmDirective"
                                 : "Vessel";

        const fs::path hPath   = fs::path(outputDir) / (className + ".h");
        const fs::path cppPath = fs::path(outputDir) / (className + ".cpp");

        auto cppType = [](PropertyType t) -> const char* {
            switch (t)
            {
                case PropertyType::Bool:   return "bool";
                case PropertyType::Int:    return "acheron::i32";
                case PropertyType::Float:  return "acheron::f32";
                case PropertyType::Vec3:   return "acheron::Vec3";
                case PropertyType::Color3: return "acheron::Vec3";
                case PropertyType::String: return "std::string";
            }
            return "acheron::f32";
        };

        std::ostringstream h;
        h << "#pragma once\n\n"
          << "#include <Acheron/Gameplay/GameplayFramework.h>\n\n"
          << "namespace game\n{\n"
          << "    class " << className << " : public acheron::" << baseClassName << "\n"
          << "    {\n"
          << "        ACH_CLASS(" << className << ", " << baseClassName << ", " << catStr << ")\n"
          << "    public:\n"
          << "        static void reflectProperties(acheron::TypeBuilder<" << className << ">& b)\n"
          << "        {\n"
          << "            b.desc(\"User-created " << baseClassName << " class forged inside Acheron Studio.\")";
        for (const auto& p : props)
        {
            if (p.name.empty()) continue;
            const std::string disp = p.displayName.empty() ? p.name : p.displayName;
            if (p.type == PropertyType::Color3)
                h << "\n             .propColor(\"" << p.name << "\", \"" << disp << "\", &" << className << "::" << p.name << ")";
            else
                h << "\n             .prop(\"" << p.name << "\", \"" << disp << "\", &" << className << "::" << p.name << ")";
        }
        h << ";\n        }\n\n";

        if (category == ClassCategory::RealmDirective)
        {
            h << "        void onRealmBegin(acheron::GameplayContext& ctx) override;\n"
              << "        void onRealmTick(acheron::GameplayContext& ctx, acheron::f32 dt) override;\n\n";
        }
        else
        {
            h << "        void onSpawn(acheron::GameplayContext& ctx) override;\n"
              << "        void onTick(acheron::GameplayContext& ctx, acheron::f32 dt) override;\n\n";
        }

        for (const auto& p : props)
        {
            if (p.name.empty()) continue;
            h << "        " << cppType(p.type) << " " << p.name << "{ " << p.defaultValue << " };\n";
        }
        h << "    };\n}\n";

        std::ostringstream cpp;
        cpp << "#include \"" << className << ".h\"\n"
            << "#include <Acheron/Core/Logger.h>\n"
            << "#include <Acheron/ECS/Components.h>\n"
            << "#include <Acheron/Scene/Scene.h>\n\n"
            << "namespace game\n{\n"
            << "    ACH_REGISTER_CLASS(" << className << ", " << baseClassName << ", " << catStr << ")\n\n";

        if (category == ClassCategory::RealmDirective)
        {
            cpp << "    void " << className << "::onRealmBegin(acheron::GameplayContext& ctx)\n"
                << "    {\n"
                << "        acheron::" << baseClassName << "::onRealmBegin(ctx);\n"
                << "        m_hud.directiveTitle = \"" << className << "\";\n"
                << "        postBanner(\"" << className << " Active!\", 3.0f);\n"
                << "    }\n\n"
                << "    void " << className << "::onRealmTick(acheron::GameplayContext& ctx, acheron::f32 dt)\n"
                << "    {\n"
                << "        acheron::" << baseClassName << "::onRealmTick(ctx, dt);\n"
                << "    }\n";
        }
        else
        {
            cpp << "    void " << className << "::onSpawn(acheron::GameplayContext& ctx)\n"
                << "    {\n"
                << "        acheron::" << baseClassName << "::onSpawn(ctx);\n"
                << "        ACH_LOG_INFO(\"Game\", \"" << className << " spawned on entity {}\", entity().index);\n"
                << "    }\n\n"
                << "    void " << className << "::onTick(acheron::GameplayContext& ctx, acheron::f32 dt)\n"
                << "    {\n"
                << "        acheron::" << baseClassName << "::onTick(ctx, dt);\n"
                << "        // Add custom per-frame gameplay behavior here\n"
                << "    }\n";
        }
        cpp << "}\n";

        {
            std::ofstream hf(hPath, std::ios::trunc);
            if (!hf.is_open()) return std::unexpected("Cannot write header: " + hPath.string());
            hf << h.str();
        }
        {
            std::ofstream cf(cppPath, std::ios::trunc);
            if (!cf.is_open()) return std::unexpected("Cannot write source: " + cppPath.string());
            cf << cpp.str();
        }

        ACH_LOG_INFO("ClassForge", "Forged C++ class '{}' -> {} & {}", className, hPath.string(), cppPath.string());
        return std::make_pair(hPath.string(), cppPath.string());
    }
}
