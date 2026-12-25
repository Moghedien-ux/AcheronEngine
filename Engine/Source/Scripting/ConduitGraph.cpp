#include <Acheron/Scripting/ConduitGraph.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/Core/Json.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace acheron
{
    namespace
    {
        std::string escapeConduitJson(const std::string& s)
        {
            std::string out;
            out.reserve(s.size() + 8);
            for (char c : s)
            {
                if (c == '\\') out += "\\\\";
                else if (c == '"') out += "\\\"";
                else if (c == '\n') out += "\\n";
                else if (c == '\r') out += "\\r";
                else if (c == '\t') out += "\\t";
                else out.push_back(c);
            }
            return out;
        }
    }

    ConduitNode& ConduitGraph::addNode(ConduitNodeKind kind, Vec2 pos)
    {
        ConduitNode n{};
        n.id   = nextId++;
        n.kind = kind;
        n.pos  = pos;

        auto inP  = [&](const char* nm, ConduitPinType t) { n.inputs.push_back({ nextId++, nm, t, false }); };
        auto outP = [&](const char* nm, ConduitPinType t) { n.outputs.push_back({ nextId++, nm, t, true }); };

        switch (kind)
        {
            case ConduitNodeKind::OnBeginPlay:
                n.title = "Event: On Begin Play";
                outP("Exec", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::OnTick:
                n.title = "Event: On Tick";
                outP("Exec", ConduitPinType::Exec);
                outP("DeltaTime", ConduitPinType::Float);
                break;
            case ConduitNodeKind::OnKeyPressed:
                n.title = "Event: Key Pressed (J)";
                n.paramInt = 'J';
                outP("Exec", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::OnAvatarNear:
                n.title = "Event: Avatar In Radius";
                n.paramFloat = 4.2f;
                outP("Exec", ConduitPinType::Exec);
                outP("Dist", ConduitPinType::Float);
                break;
            case ConduitNodeKind::OnTimerInterval:
                n.title = "Event: Timer Interval";
                n.paramFloat = 2.0f;
                outP("Exec", ConduitPinType::Exec);
                outP("Elapsed", ConduitPinType::Float);
                break;
            case ConduitNodeKind::Branch:
                n.title = "Flow: Branch (If)";
                inP("Exec", ConduitPinType::Exec);
                inP("Condition", ConduitPinType::Bool);
                outP("True", ConduitPinType::Exec);
                outP("False", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::Sequence:
                n.title = "Flow: Sequence";
                inP("Exec", ConduitPinType::Exec);
                outP("Then 0", ConduitPinType::Exec);
                outP("Then 1", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::DoOnce:
                n.title = "Flow: Do Once";
                inP("Exec", ConduitPinType::Exec);
                outP("Exec", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::FlipFlop:
                n.title = "Flow: FlipFlop";
                inP("Exec", ConduitPinType::Exec);
                outP("A", ConduitPinType::Exec);
                outP("B", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::CooldownGate:
                n.title = "Flow: Cooldown Gate";
                n.paramFloat = 3.0f;
                inP("Exec", ConduitPinType::Exec);
                outP("Passed", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::GetTime:
                n.title = "Query: Elapsed Time";
                outP("Seconds", ConduitPinType::Float);
                break;
            case ConduitNodeKind::SinWave:
                n.title = "Math: Sine Wave";
                n.paramFloat  = 2.0f;
                n.paramFloatB = 0.45f;
                inP("Input", ConduitPinType::Float);
                outP("Value", ConduitPinType::Float);
                break;
            case ConduitNodeKind::MultiplyFloat:
                n.title = "Math: Multiply";
                n.paramFloat = 1.0f;
                inP("A", ConduitPinType::Float);
                inP("B", ConduitPinType::Float);
                outP("Out", ConduitPinType::Float);
                break;
            case ConduitNodeKind::MathAdd:
                n.title = "Math: Add";
                n.paramFloat = 1.0f;
                inP("A", ConduitPinType::Float);
                inP("B", ConduitPinType::Float);
                outP("Out", ConduitPinType::Float);
                break;
            case ConduitNodeKind::CompareLess:
                n.title = "Logic: A < B";
                n.paramFloat = 4.5f;
                inP("A", ConduitPinType::Float);
                outP("Result", ConduitPinType::Bool);
                break;
            case ConduitNodeKind::CompareGreater:
                n.title = "Logic: A > B";
                n.paramFloat = 1.0f;
                inP("A", ConduitPinType::Float);
                outP("Result", ConduitPinType::Bool);
                break;
            case ConduitNodeKind::RandomRange:
                n.title = "Math: Random Range";
                n.paramFloat  = 0.0f;
                n.paramFloatB = 1.0f;
                outP("Value", ConduitPinType::Float);
                break;
            case ConduitNodeKind::DistanceToAvatar:
                n.title = "Query: Dist To Avatar";
                outP("Meters", ConduitPinType::Float);
                break;
            case ConduitNodeKind::GetVariable:
                n.title = "Var: Get Float";
                n.paramString = "energy";
                outP("Value", ConduitPinType::Float);
                break;
            case ConduitNodeKind::SetVariable:
                n.title = "Var: Set Float";
                n.paramString = "energy";
                n.paramFloat  = 1.0f;
                inP("Exec", ConduitPinType::Exec);
                inP("Value", ConduitPinType::Float);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::RotateEntity:
                n.title = "Action: Rotate Entity";
                n.paramVec3 = { 0.0f, 55.0f, 0.0f };
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::HoverEntity:
                n.title = "Action: Hover Offset Y";
                n.paramFloat = 0.35f;
                inP("Exec", ConduitPinType::Exec);
                inP("OffsetY", ConduitPinType::Float);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::ScaleEntity:
                n.title = "Action: Set Uniform Scale";
                n.paramFloat = 1.25f;
                inP("Exec", ConduitPinType::Exec);
                inP("Scale", ConduitPinType::Float);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::MoveEntity:
                n.title = "Action: Move Velocity";
                n.paramVec3 = { 0.0f, 0.0f, 1.5f };
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::SetLightIntensity:
                n.title = "Light: Set Intensity";
                n.paramFloat = 24.0f;
                inP("Exec", ConduitPinType::Exec);
                inP("Intensity", ConduitPinType::Float);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::SetLightColor:
                n.title = "Light: Set Color";
                n.paramVec3 = { 0.30f, 0.86f, 1.0f };
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::SetColorTint:
                n.title = "Material: Set Tint";
                n.paramVec3 = { 1.0f, 0.78f, 0.30f };
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::ApplyImpulse:
                n.title = "Physics: Apply Impulse";
                n.paramVec3 = { 0.0f, 8.5f, 0.0f };
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::SpawnOrb:
                n.title = "Action: Launch Aether Orb";
                n.paramVec3 = { 0.0f, 5.0f, 8.0f };
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::BurstParticles:
                n.title = "VFX: Burst Ember Sparks";
                n.paramInt = 36;
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::PlaySound:
                n.title = "Audio: Play Chime SFX";
                n.paramFloat = 0.8f;
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::PostBanner:
                n.title = "HUD: Show Banner";
                n.paramString = "CONDUIT TRIGGERED: Aether Shrine Activated!";
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
            case ConduitNodeKind::AddScore:
                n.title = "Realm: Add Score";
                n.paramInt = 150;
                inP("Exec", ConduitPinType::Exec);
                outP("Next", ConduitPinType::Exec);
                break;
        }
        nodes.push_back(std::move(n));
        return nodes.back();
    }

    void ConduitGraph::removeNode(u32 nodeId)
    {
        std::erase_if(links, [&](const ConduitLink& l) { return l.fromNode == nodeId || l.toNode == nodeId; });
        std::erase_if(nodes, [&](const ConduitNode& nd) { return nd.id == nodeId; });
    }

    void ConduitGraph::addLink(u32 fromNode, u32 fromPinIdx, u32 toNode, u32 toPinIdx)
    {
        const auto* fn = findNode(fromNode);
        const auto* tn = findNode(toNode);
        if (!fn || !tn || fromNode == toNode) return;
        if (fromPinIdx >= fn->outputs.size() || toPinIdx >= tn->inputs.size()) return;

        const u32 fPin = fn->outputs[fromPinIdx].id;
        const u32 tPin = tn->inputs[toPinIdx].id;

        if (fn->outputs[fromPinIdx].type == ConduitPinType::Exec)
            std::erase_if(links, [&](const ConduitLink& l) { return l.fromNode == fromNode && l.fromPin == fPin; });
        else
            std::erase_if(links, [&](const ConduitLink& l) { return l.toNode == toNode && l.toPin == tPin; });

        links.push_back({ nextId++, fromNode, fPin, toNode, tPin, -10.0f });
    }

    void ConduitGraph::removeLink(u32 linkId)
    {
        std::erase_if(links, [&](const ConduitLink& l) { return l.id == linkId; });
    }

    void ConduitGraph::clear()
    {
        nodes.clear();
        links.clear();
        variables.clear();
        nextId = 1;
    }

    void ConduitGraph::resetRuntimeState()
    {
        variables.clear();
        for (auto& n : nodes)
        {
            n.runtimeLatched   = false;
            n.runtimeToggle    = false;
            n.runtimeTimer     = 0.0f;
            n.lastFiredElapsed = -10.0f;
        }
        for (auto& l : links)
        {
            l.lastFiredElapsed = -10.0f;
        }
    }

    ConduitNode* ConduitGraph::findNode(u32 id)
    {
        for (auto& n : nodes) if (n.id == id) return &n;
        return nullptr;
    }

    const ConduitNode* ConduitGraph::findNode(u32 id) const
    {
        for (const auto& n : nodes) if (n.id == id) return &n;
        return nullptr;
    }

    ConduitGraph::EvalValue ConduitGraph::evaluateInputData(
        u32 nodeId, usize inputIdx, ecs::EntityId owner, GameplayContext& ctx, f32 dt, u32 depth)
    {
        EvalValue val{};
        if (depth > 16) return val;
        const auto* n = findNode(nodeId);
        if (!n || inputIdx >= n->inputs.size()) return val;

        const u32 targetPin = n->inputs[inputIdx].id;
        for (auto& lk : links)
        {
            if (lk.toNode == nodeId && lk.toPin == targetPin)
            {
                auto* src = findNode(lk.fromNode);
                if (!src) return val;
                src->lastFiredElapsed = ctx.elapsedTime;
                lk.lastFiredElapsed   = ctx.elapsedTime;
                switch (src->kind)
                {
                    case ConduitNodeKind::OnTick:
                        val.f = dt;
                        return val;
                    case ConduitNodeKind::OnTimerInterval:
                    case ConduitNodeKind::GetTime:
                        val.f = ctx.elapsedTime;
                        return val;
                    case ConduitNodeKind::SinWave:
                    {
                        const auto inV = evaluateInputData(src->id, 0, owner, ctx, dt, depth + 1);
                        const f32 ph = (inV.f != 0.0f) ? inV.f : ctx.elapsedTime;
                        val.f = std::sin(ph * src->paramFloat) * src->paramFloatB;
                        return val;
                    }
                    case ConduitNodeKind::MultiplyFloat:
                    {
                        const auto a = evaluateInputData(src->id, 0, owner, ctx, dt, depth + 1);
                        const auto b = evaluateInputData(src->id, 1, owner, ctx, dt, depth + 1);
                        val.f = a.f * (b.f != 0.0f ? b.f : src->paramFloat);
                        return val;
                    }
                    case ConduitNodeKind::MathAdd:
                    {
                        const auto a = evaluateInputData(src->id, 0, owner, ctx, dt, depth + 1);
                        const auto b = evaluateInputData(src->id, 1, owner, ctx, dt, depth + 1);
                        val.f = a.f + (b.f != 0.0f ? b.f : src->paramFloat);
                        return val;
                    }
                    case ConduitNodeKind::RandomRange:
                    {
                        const f32 h = std::sin(ctx.elapsedTime * 127.1f + static_cast<f32>(src->id) * 311.7f) * 43758.5453f;
                        const f32 frac = h - std::floor(h);
                        val.f = src->paramFloat + frac * (src->paramFloatB - src->paramFloat);
                        return val;
                    }
                    case ConduitNodeKind::DistanceToAvatar:
                    case ConduitNodeKind::OnAvatarNear:
                    {
                        f32 dist = 999.0f;
                        if (ctx.scene)
                        {
                            const auto av = ctx.scene->findPrimaryAvatar();
                            const auto* tOwn = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner);
                            const auto* tAv  = av.isValid() ? ctx.scene->registry().tryGet<ecs::TransformComponent>(av) : nullptr;
                            if (tOwn && tAv) dist = (tOwn->worldPosition - tAv->worldPosition).length();
                        }
                        val.f = dist;
                        return val;
                    }
                    case ConduitNodeKind::CompareLess:
                    {
                        const auto a = evaluateInputData(src->id, 0, owner, ctx, dt, depth + 1);
                        val.b = (a.f < src->paramFloat);
                        return val;
                    }
                    case ConduitNodeKind::CompareGreater:
                    {
                        const auto a = evaluateInputData(src->id, 0, owner, ctx, dt, depth + 1);
                        val.b = (a.f > src->paramFloat);
                        return val;
                    }
                    case ConduitNodeKind::GetVariable:
                    {
                        if (const auto it = variables.find(src->paramString); it != variables.end())
                            val.f = it->second;
                        else
                            val.f = src->paramFloat;
                        return val;
                    }
                    default: break;
                }
            }
        }
        return val;
    }

    void ConduitGraph::executeFrom(
        u32 startNodeId, usize outExecPinIdx, ecs::EntityId owner, GameplayContext& ctx, f32 dt, u32 depth)
    {
        if (depth > 24) return;
        auto* src = findNode(startNodeId);
        if (!src || outExecPinIdx >= src->outputs.size()) return;
        src->lastFiredElapsed = ctx.elapsedTime;

        const u32 outPinId = src->outputs[outExecPinIdx].id;
        u32 nextNodeId = 0;
        for (auto& lk : links)
        {
            if (lk.fromNode == startNodeId && lk.fromPin == outPinId)
            {
                lk.lastFiredElapsed = ctx.elapsedTime;
                nextNodeId = lk.toNode;
                break;
            }
        }
        if (nextNodeId == 0) return;

        auto* dst = findNode(nextNodeId);
        if (!dst) return;
        dst->lastFiredElapsed = ctx.elapsedTime;

        switch (dst->kind)
        {
            case ConduitNodeKind::Branch:
            {
                const auto cond = evaluateInputData(dst->id, 1, owner, ctx, dt, depth + 1);
                executeFrom(dst->id, cond.b ? 0 : 1, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::Sequence:
            {
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                executeFrom(dst->id, 1, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::DoOnce:
            {
                if (!dst->runtimeLatched)
                {
                    dst->runtimeLatched = true;
                    executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                }
                break;
            }
            case ConduitNodeKind::FlipFlop:
            {
                const bool takeA = !dst->runtimeToggle;
                dst->runtimeToggle = !dst->runtimeToggle;
                executeFrom(dst->id, takeA ? 0 : 1, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::CooldownGate:
            {
                if (!dst->runtimeLatched || (ctx.elapsedTime - dst->runtimeTimer) >= (std::max)(0.05f, dst->paramFloat))
                {
                    dst->runtimeLatched = true;
                    dst->runtimeTimer   = ctx.elapsedTime;
                    executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                }
                break;
            }
            case ConduitNodeKind::SetVariable:
            {
                const auto inVal = evaluateInputData(dst->id, 1, owner, ctx, dt, depth + 1);
                const bool hasLink = std::any_of(links.begin(), links.end(), [&](const ConduitLink& l) {
                    return l.toNode == dst->id && dst->inputs.size() > 1 && l.toPin == dst->inputs[1].id;
                });
                variables[dst->paramString] = hasLink ? inVal.f : dst->paramFloat;
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::RotateEntity:
            {
                if (ctx.scene)
                {
                    if (auto* tr = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner))
                    {
                        const Quat dq = Quat::fromEulerDeg(dst->paramVec3 * dt);
                        tr->rotation = (tr->rotation * dq).normalized();
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::HoverEntity:
            {
                if (ctx.scene)
                {
                    if (auto* tr = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner))
                    {
                        if (!dst->runtimeLatched)
                        {
                            dst->paramVec3 = tr->position;
                            dst->runtimeLatched = true;
                        }
                        const auto off = evaluateInputData(dst->id, 1, owner, ctx, dt, depth + 1);
                        const f32 dy = (off.f != 0.0f) ? off.f : std::sin(ctx.elapsedTime * 2.2f) * dst->paramFloat;
                        tr->position.y = dst->paramVec3.y + dy;
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::ScaleEntity:
            {
                if (ctx.scene)
                {
                    if (auto* tr = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner))
                    {
                        const auto sVal = evaluateInputData(dst->id, 1, owner, ctx, dt, depth + 1);
                        const f32 sc = (sVal.f > 0.05f) ? sVal.f : dst->paramFloat;
                        tr->scale = { sc, sc, sc };
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::MoveEntity:
            {
                if (ctx.scene)
                {
                    if (auto* tr = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner))
                    {
                        tr->position += dst->paramVec3 * dt;
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::SetLightIntensity:
            {
                if (ctx.scene)
                {
                    if (auto* lgt = ctx.scene->registry().tryGet<ecs::LightComponent>(owner))
                    {
                        const auto inVal = evaluateInputData(dst->id, 1, owner, ctx, dt, depth + 1);
                        const bool hasLink = std::any_of(links.begin(), links.end(), [&](const ConduitLink& l) {
                            return l.toNode == dst->id && dst->inputs.size() > 1 && l.toPin == dst->inputs[1].id;
                        });
                        lgt->intensity = (std::max)(0.0f, hasLink ? inVal.f : dst->paramFloat);
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::SetLightColor:
            {
                if (ctx.scene)
                {
                    if (auto* lgt = ctx.scene->registry().tryGet<ecs::LightComponent>(owner))
                    {
                        lgt->color = dst->paramVec3;
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::SetColorTint:
            {
                if (ctx.scene)
                {
                    if (auto* mr = ctx.scene->registry().tryGet<ecs::MeshRendererComponent>(owner))
                    {
                        mr->colorTint = { dst->paramVec3.x, dst->paramVec3.y, dst->paramVec3.z, mr->colorTint.w };
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::ApplyImpulse:
            {
                if (ctx.scene)
                {
                    if (auto* rb = ctx.scene->registry().tryGet<ecs::RigidBodyComponent>(owner))
                    {
                        rb->velocity += dst->paramVec3;
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::SpawnOrb:
            {
                if (ctx.scene && ctx.launchOrb)
                {
                    if (const auto* tr = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner))
                    {
                        ctx.launchOrb(tr->worldPosition + Vec3{ 0.0f, 1.4f, 0.0f }, dst->paramVec3);
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::BurstParticles:
            {
                if (ctx.scene)
                {
                    if (auto* em = ctx.scene->registry().tryGet<ecs::EmberEmitterComponent>(owner))
                    {
                        em->burst(static_cast<u32>((std::max)(1, dst->paramInt)));
                    }
                    else if (const auto* tr = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner))
                    {
                        EmberVFXSystem::triggerWorldBurst(*ctx.scene, tr->worldPosition, EmberPreset::ArcaneSparks,
                            static_cast<u32>((std::max)(1, dst->paramInt)));
                    }
                }
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::PlaySound:
            {
                if (ctx.audio) ctx.audio->playEffect(SoundEffect::UiClick, std::clamp(dst->paramFloat, 0.05f, 1.0f));
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::PostBanner:
            {
                if (ctx.postBanner) ctx.postBanner(dst->paramString);
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            case ConduitNodeKind::AddScore:
            {
                if (ctx.addScore) ctx.addScore(dst->paramInt);
                executeFrom(dst->id, 0, owner, ctx, dt, depth + 1);
                break;
            }
            default: break;
        }
    }

    void ConduitGraph::triggerBeginPlay(ecs::EntityId owner, GameplayContext& ctx)
    {
        if (!enabled) return;
        for (const auto& n : nodes)
        {
            if (n.kind == ConduitNodeKind::OnBeginPlay)
            {
                executeFrom(n.id, 0, owner, ctx, 0.016f, 0);
            }
        }
    }

    void ConduitGraph::tick(ecs::EntityId owner, GameplayContext& ctx, f32 dt)
    {
        if (!enabled) return;
        for (usize i = 0; i < nodes.size(); ++i)
        {
            const ConduitNodeKind kind = nodes[i].kind;
            const u32 nodeId           = nodes[i].id;
            if (kind == ConduitNodeKind::OnTick)
            {
                executeFrom(nodeId, 0, owner, ctx, dt, 0);
            }
            else if (kind == ConduitNodeKind::OnTimerInterval)
            {
                nodes[i].runtimeTimer += dt;
                const f32 period = (std::max)(0.05f, nodes[i].paramFloat);
                if (nodes[i].runtimeTimer >= period)
                {
                    nodes[i].runtimeTimer -= period;
                    executeFrom(nodeId, 0, owner, ctx, dt, 0);
                }
            }
            else if (kind == ConduitNodeKind::OnKeyPressed && ctx.input && !ctx.inputCapturedByUi)
            {
                if (ctx.input->isKeyPressed(nodes[i].paramInt))
                {
                    executeFrom(nodeId, 0, owner, ctx, dt, 0);
                }
            }
            else if (kind == ConduitNodeKind::OnAvatarNear && ctx.scene)
            {
                const auto av = ctx.scene->findPrimaryAvatar();
                const auto* tOwn = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner);
                const auto* tAv  = av.isValid() ? ctx.scene->registry().tryGet<ecs::TransformComponent>(av) : nullptr;
                if (tOwn && tAv && (tOwn->worldPosition - tAv->worldPosition).length() <= nodes[i].paramFloat)
                {
                    executeFrom(nodeId, 0, owner, ctx, dt, 0);
                }
            }
        }
    }

    Result<void> ConduitGraph::saveToFile(const std::string& path) const
    {
        std::error_code ec;
        const std::filesystem::path p(path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);

        std::ostringstream out;
        out << std::fixed << std::setprecision(4);
        out << "{\n"
            << "  \"format\": \"AcheronConduit\",\n"
            << "  \"version\": 2,\n"
            << "  \"name\": \"" << escapeConduitJson(name) << "\",\n"
            << "  \"enabled\": " << (enabled ? "true" : "false") << ",\n"
            << "  \"nodes\": [\n";

        for (usize i = 0; i < nodes.size(); ++i)
        {
            const auto& n = nodes[i];
            out << "    {\n"
                << "      \"id\": " << n.id << ",\n"
                << "      \"kind\": " << static_cast<int>(n.kind) << ",\n"
                << "      \"title\": \"" << escapeConduitJson(n.title) << "\",\n"
                << "      \"pos\": [" << n.pos.x << ", " << n.pos.y << "],\n"
                << "      \"paramFloat\": " << n.paramFloat << ",\n"
                << "      \"paramFloatB\": " << n.paramFloatB << ",\n"
                << "      \"paramVec3\": [" << n.paramVec3.x << ", " << n.paramVec3.y << ", " << n.paramVec3.z << "],\n"
                << "      \"paramString\": \"" << escapeConduitJson(n.paramString) << "\",\n"
                << "      \"paramInt\": " << n.paramInt << "\n"
                << "    }" << (i + 1 < nodes.size() ? "," : "") << "\n";
        }
        out << "  ],\n"
            << "  \"links\": [\n";

        bool firstLink = true;
        for (const auto& l : links)
        {
            const auto* fn = findNode(l.fromNode);
            const auto* tn = findNode(l.toNode);
            if (!fn || !tn) continue;
            i32 fIdx = -1, tIdx = -1;
            for (usize i = 0; i < fn->outputs.size(); ++i) if (fn->outputs[i].id == l.fromPin) fIdx = static_cast<i32>(i);
            for (usize i = 0; i < tn->inputs.size();  ++i) if (tn->inputs[i].id  == l.toPin)   tIdx = static_cast<i32>(i);
            if (fIdx < 0 || tIdx < 0) continue;

            if (!firstLink) out << ",\n";
            firstLink = false;
            out << "    { \"fromNode\": " << l.fromNode << ", \"fromPinIdx\": " << fIdx
                << ", \"toNode\": " << l.toNode << ", \"toPinIdx\": " << tIdx << " }";
        }
        out << "\n  ]\n}\n";

        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return std::unexpected("Failed to open Conduit file for writing: " + path);
        const std::string text = out.str();
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!f.good()) return std::unexpected("Failed to write Conduit file: " + path);
        return {};
    }

    Result<void> ConduitGraph::loadFromFile(const std::string& path)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f) return std::unexpected("Failed to open Conduit file: " + path);
        std::ostringstream ss;
        ss << f.rdbuf();

        auto parsed = JsonValue::parse(ss.str());
        if (!parsed || !parsed->isObject())
            return std::unexpected("Invalid .achconduit JSON: " + path);

        const auto& root = *parsed;
        clear();
        if (root.contains("name"))    name    = root["name"].asString();
        if (root.contains("enabled")) enabled = root["enabled"].asBool(true);

        std::unordered_map<u32, u32> oldToNewId;
        if (root.contains("nodes") && root["nodes"].isArray())
        {
            for (const auto& jn : root["nodes"].asArray())
            {
                if (!jn.isObject()) continue;
                const u32 oldId = jn["id"].asUint(0);
                const auto kind = static_cast<ConduitNodeKind>(jn["kind"].asInt(0));
                Vec2 pos{ 0.0f, 0.0f };
                if (jn.contains("pos") && jn["pos"].size() >= 2)
                    pos = { jn["pos"][0].asFloat(), jn["pos"][1].asFloat() };

                ConduitNode& nd = addNode(kind, pos);
                if (jn.contains("title") && !jn["title"].asString().empty())
                    nd.title = jn["title"].asString();
                if (jn.contains("paramFloat"))  nd.paramFloat  = jn["paramFloat"].asFloat(nd.paramFloat);
                if (jn.contains("paramFloatB")) nd.paramFloatB = jn["paramFloatB"].asFloat(nd.paramFloatB);
                if (jn.contains("paramVec3") && jn["paramVec3"].size() >= 3)
                    nd.paramVec3 = { jn["paramVec3"][0].asFloat(), jn["paramVec3"][1].asFloat(), jn["paramVec3"][2].asFloat() };
                if (jn.contains("paramString")) nd.paramString = jn["paramString"].asString();
                if (jn.contains("paramInt"))    nd.paramInt    = jn["paramInt"].asInt(nd.paramInt);
                oldToNewId[oldId] = nd.id;
            }
        }

        if (root.contains("links") && root["links"].isArray())
        {
            for (const auto& jl : root["links"].asArray())
            {
                if (!jl.isObject()) continue;
                const u32 oldFrom = jl["fromNode"].asUint(0);
                const u32 oldTo   = jl["toNode"].asUint(0);
                const auto itF = oldToNewId.find(oldFrom);
                const auto itT = oldToNewId.find(oldTo);
                if (itF != oldToNewId.end() && itT != oldToNewId.end())
                {
                    addLink(itF->second, jl["fromPinIdx"].asUint(0), itT->second, jl["toPinIdx"].asUint(0));
                }
            }
        }

        return {};
    }

    ConduitGraph ConduitGraph::createProximityAltarPreset()
    {
        ConduitGraph g;
        g.name = "ProximityAltarPulse";
        g.nodes.reserve(16);

        const u32 tick   = g.addNode(ConduitNodeKind::OnTick,         {  20,  25 }).id;
        const u32 seq    = g.addNode(ConduitNodeKind::Sequence,       { 220,  25 }).id;
        const u32 rot    = g.addNode(ConduitNodeKind::RotateEntity,   { 430,  15 }).id; g.findNode(rot)->paramVec3 = { 0.0f, 48.0f, 0.0f };
        const u32 timeN  = g.addNode(ConduitNodeKind::GetTime,        { 220, 125 }).id;
        const u32 sinW   = g.addNode(ConduitNodeKind::SinWave,        { 430, 115 }).id; g.findNode(sinW)->paramFloat = 2.4f; g.findNode(sinW)->paramFloatB = 0.28f;
        const u32 hover  = g.addNode(ConduitNodeKind::HoverEntity,    { 660,  85 }).id;

        const u32 nearEv = g.addNode(ConduitNodeKind::OnAvatarNear,   {  20, 220 }).id; g.findNode(nearEv)->paramFloat = 4.6f;
        const u32 once   = g.addNode(ConduitNodeKind::DoOnce,         { 230, 220 }).id;
        const u32 burst  = g.addNode(ConduitNodeKind::BurstParticles, { 430, 220 }).id; g.findNode(burst)->paramInt = 55;
        const u32 banner = g.addNode(ConduitNodeKind::PostBanner,     { 660, 220 }).id; g.findNode(banner)->paramString = "AETHER ALTAR AWAKENED (+150 SCORE)";
        const u32 score  = g.addNode(ConduitNodeKind::AddScore,       { 890, 220 }).id; g.findNode(score)->paramInt = 150;

        g.addLink(tick, 0, seq, 0);
        g.addLink(seq, 0, rot, 0);
        g.addLink(seq, 1, hover, 0);
        g.addLink(timeN, 0, sinW, 0);
        g.addLink(sinW, 0, hover, 1);

        g.addLink(nearEv, 0, once, 0);
        g.addLink(once, 0, burst, 0);
        g.addLink(burst, 0, banner, 0);
        g.addLink(banner, 0, score, 0);
        return g;
    }

    ConduitGraph ConduitGraph::createFloatingStonePreset()
    {
        ConduitGraph g;
        g.name = "FloatingStoneOscillator";
        g.nodes.reserve(8);
        const u32 tick  = g.addNode(ConduitNodeKind::OnTick,       {  30,  40 }).id;
        const u32 tm    = g.addNode(ConduitNodeKind::GetTime,      {  30, 150 }).id;
        const u32 sw    = g.addNode(ConduitNodeKind::SinWave,      { 250, 145 }).id; g.findNode(sw)->paramFloat = 1.6f; g.findNode(sw)->paramFloatB = 0.65f;
        const u32 hover = g.addNode(ConduitNodeKind::HoverEntity,  { 480,  65 }).id;
        const u32 rot   = g.addNode(ConduitNodeKind::RotateEntity, { 720,  65 }).id; g.findNode(rot)->paramVec3 = { 0, 45, 0 };

        g.addLink(tick, 0, hover, 0);
        g.addLink(tm, 0, sw, 0);
        g.addLink(sw, 0, hover, 1);
        g.addLink(hover, 0, rot, 0);
        return g;
    }

    ConduitGraph ConduitGraph::createInteractiveBeaconPreset()
    {
        ConduitGraph g;
        g.name = "InteractiveBeaconToggle";
        g.nodes.reserve(8);
        const u32 key   = g.addNode(ConduitNodeKind::OnKeyPressed,   {  30,  70 }).id; g.findNode(key)->paramInt = 'J';
        const u32 ff    = g.addNode(ConduitNodeKind::FlipFlop,       { 240,  70 }).id;
        const u32 scBig = g.addNode(ConduitNodeKind::ScaleEntity,    { 460,  25 }).id; g.findNode(scBig)->paramFloat = 1.45f;
        const u32 scNrm = g.addNode(ConduitNodeKind::ScaleEntity,    { 460, 130 }).id; g.findNode(scNrm)->paramFloat = 1.00f;
        const u32 vfx   = g.addNode(ConduitNodeKind::BurstParticles, { 690,  25 }).id; g.findNode(vfx)->paramInt = 48;
        const u32 sfx   = g.addNode(ConduitNodeKind::PlaySound,      { 690, 130 }).id;

        g.addLink(key, 0, ff, 0);
        g.addLink(ff, 0, scBig, 0);
        g.addLink(ff, 1, scNrm, 0);
        g.addLink(scBig, 0, vfx, 0);
        g.addLink(scNrm, 0, sfx, 0);
        return g;
    }
}
