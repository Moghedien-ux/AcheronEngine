#include <Acheron/Scripting/ConduitGraph.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <cmath>

namespace acheron
{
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
            case ConduitNodeKind::GetTime:
                n.title = "Query: Elapsed Time";
                outP("Seconds", ConduitPinType::Float);
                break;
            case ConduitNodeKind::SinWave:
                n.title = "Math: Sine Wave";
                n.paramFloat  = 2.0f; // freq
                n.paramFloatB = 0.45f; // amp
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
            case ConduitNodeKind::CompareLess:
                n.title = "Logic: A < B";
                n.paramFloat = 4.5f;
                inP("A", ConduitPinType::Float);
                outP("Result", ConduitPinType::Bool);
                break;
            case ConduitNodeKind::DistanceToAvatar:
                n.title = "Query: Dist To Avatar";
                outP("Meters", ConduitPinType::Float);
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

        // Exec outputs connect 1-to-1; data inputs connect 1-to-1
        if (fn->outputs[fromPinIdx].type == ConduitPinType::Exec)
            std::erase_if(links, [&](const ConduitLink& l) { return l.fromNode == fromNode && l.fromPin == fPin; });
        else
            std::erase_if(links, [&](const ConduitLink& l) { return l.toNode == toNode && l.toPin == tPin; });

        links.push_back({ nextId++, fromNode, fPin, toNode, tPin });
    }

    void ConduitGraph::removeLink(u32 linkId)
    {
        std::erase_if(links, [&](const ConduitLink& l) { return l.id == linkId; });
    }

    void ConduitGraph::clear()
    {
        nodes.clear();
        links.clear();
        nextId = 1;
    }

    void ConduitGraph::resetRuntimeState()
    {
        for (auto& n : nodes)
        {
            n.runtimeLatched   = false;
            n.runtimeToggle    = false;
            n.lastFiredElapsed = -10.0f;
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
        for (const auto& lk : links)
        {
            if (lk.toNode == nodeId && lk.toPin == targetPin)
            {
                auto* src = findNode(lk.fromNode);
                if (!src) return val;
                src->lastFiredElapsed = ctx.elapsedTime;
                switch (src->kind)
                {
                    case ConduitNodeKind::OnTick:
                        val.f = dt;
                        return val;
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
                    case ConduitNodeKind::DistanceToAvatar:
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
        for (const auto& lk : links)
        {
            if (lk.fromNode == startNodeId && lk.fromPin == outPinId)
            {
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
                if (ctx.audio) ctx.audio->playEffect(SoundEffect::UiClick, 0.6f);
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
        for (const auto& n : nodes)
        {
            if (n.kind == ConduitNodeKind::OnTick)
            {
                executeFrom(n.id, 0, owner, ctx, dt, 0);
            }
            else if (n.kind == ConduitNodeKind::OnKeyPressed && ctx.input && !ctx.inputCapturedByUi)
            {
                if (ctx.input->isKeyPressed(n.paramInt))
                {
                    executeFrom(n.id, 0, owner, ctx, dt, 0);
                }
            }
            else if (n.kind == ConduitNodeKind::OnAvatarNear && ctx.scene)
            {
                const auto av = ctx.scene->findPrimaryAvatar();
                const auto* tOwn = ctx.scene->registry().tryGet<ecs::TransformComponent>(owner);
                const auto* tAv  = av.isValid() ? ctx.scene->registry().tryGet<ecs::TransformComponent>(av) : nullptr;
                if (tOwn && tAv && (tOwn->worldPosition - tAv->worldPosition).length() <= n.paramFloat)
                {
                    executeFrom(n.id, 0, owner, ctx, dt, 0);
                }
            }
        }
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
