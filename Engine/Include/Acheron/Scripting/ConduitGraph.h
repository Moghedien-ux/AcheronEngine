#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Math/Math.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    enum class ConduitPinType : u8
    {
        Exec = 0,
        Float,
        Bool,
        Vec3,
        String
    };

    enum class ConduitNodeKind : u8
    {
        // Events
        OnBeginPlay = 0,
        OnTick,
        OnKeyPressed,
        OnAvatarNear,
        OnTimerInterval,
        // Flow
        Branch,
        Sequence,
        DoOnce,
        FlipFlop,
        CooldownGate,
        // Data & Variables & Math
        GetTime,
        SinWave,
        MultiplyFloat,
        MathAdd,
        CompareLess,
        CompareGreater,
        RandomRange,
        DistanceToAvatar,
        GetVariable,
        SetVariable,
        // Actions
        RotateEntity,
        HoverEntity,
        ScaleEntity,
        MoveEntity,
        SetLightIntensity,
        SetLightColor,
        SetColorTint,
        ApplyImpulse,
        SpawnOrb,
        BurstParticles,
        PlaySound,
        PostBanner,
        AddScore
    };

    struct ConduitPin
    {
        u32 id{ 0 };
        std::string name;
        ConduitPinType type{ ConduitPinType::Exec };
        bool isOutput{ false };
    };

    struct ConduitNode
    {
        u32 id{ 0 };
        ConduitNodeKind kind{ ConduitNodeKind::OnTick };
        std::string title;
        Vec2 pos{ 0.0f, 0.0f };
        std::vector<ConduitPin> inputs;
        std::vector<ConduitPin> outputs;

        // Node parameters
        f32 paramFloat{ 1.0f };
        f32 paramFloatB{ 2.0f };
        Vec3 paramVec3{ 0.0f, 45.0f, 0.0f };
        std::string paramString{ "Sanctuary Awakened!" };
        i32 paramInt{ 100 };

        // Runtime state (reset on Stop Play Mode)
        bool runtimeLatched{ false };
        bool runtimeToggle{ false };
        f32 runtimeTimer{ 0.0f };
        f32 lastFiredElapsed{ -10.0f };
    };

    struct ConduitLink
    {
        u32 id{ 0 };
        u32 fromNode{ 0 };
        u32 fromPin{ 0 };
        u32 toNode{ 0 };
        u32 toPin{ 0 };
        f32 lastFiredElapsed{ -10.0f };
    };

    class ConduitGraph final
    {
    public:
        std::string name{ "ProximityAltarPulse" };
        bool enabled{ true };
        std::vector<ConduitNode> nodes;
        std::vector<ConduitLink> links;
        std::unordered_map<std::string, f32> variables;
        u32 nextId{ 1 };

        ConduitNode& addNode(ConduitNodeKind kind, Vec2 pos);
        void removeNode(u32 nodeId);
        void addLink(u32 fromNode, u32 fromPinIdx, u32 toNode, u32 toPinIdx);
        void removeLink(u32 linkId);
        void clear();
        void resetRuntimeState();

        [[nodiscard]] ConduitNode* findNode(u32 id);
        [[nodiscard]] const ConduitNode* findNode(u32 id) const;

        // Live runtime execution hooks
        void triggerBeginPlay(ecs::EntityId owner, GameplayContext& ctx);
        void tick(ecs::EntityId owner, GameplayContext& ctx, f32 dt);

        // JSON persistence (.achconduit)
        Result<void> saveToFile(const std::string& path) const;
        Result<void> loadFromFile(const std::string& path);

        // Built-in visual script presets
        static ConduitGraph createProximityAltarPreset();
        static ConduitGraph createFloatingStonePreset();
        static ConduitGraph createInteractiveBeaconPreset();

    private:
        struct EvalValue
        {
            f32 f{ 0.0f };
            bool b{ false };
            Vec3 v{ 0.0f };
            std::string s;
        };

        EvalValue evaluateInputData(u32 nodeId, usize inputIdx, ecs::EntityId owner, GameplayContext& ctx, f32 dt, u32 depth);
        void executeFrom(u32 startNodeId, usize outExecPinIdx, ecs::EntityId owner, GameplayContext& ctx, f32 dt, u32 depth);
    };
}
