#pragma once
// Effects (T25.5): particle effects as assets (.achfx). An effect has layers, a layer has blocks in five stages: Spawn, Start, Move,
// Look, Events. Every layer becomes one compute shader. The numbers lie in a buffer, so only another set of blocks compiles anew.
// Docs/Gameplay/Phase25.md.
#include <Acheron/Core/Json.h>
#include <Acheron/Math/Math.h>
#include <Acheron/World/Components.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }
namespace acheron::world { class Scene; }

namespace acheron::vfx
{
    inline constexpr std::string_view kEffectExtension = ".achfx";
    inline constexpr u32 kCurveSamples = 32;
    inline constexpr u32 kFirstValue   = 5;   // before it: right, up, forward of the entity, its speed and how far it moved

    enum class Stage : u8 { Spawn, Start, Move, Look, Event };
    enum class FieldType : u8 { Number, Vector, Color, Flag, Choice, Text, Texture, Mesh, Material, Layer };
    enum class ValueKind : u8 { Fixed, Random, Curve, Parameter };  // Curve: over the life of the particle; in Spawn and Start over the time of the effect

    struct Key { f32 at{ 0.0f }; Vec4 value{}; };

    struct Value
    {
        ValueKind kind{ ValueKind::Fixed };
        Vec4 a{}, b{};              // Fixed: a; Random: from a to b; Parameter: times a
        std::vector<Key> keys;
        std::string text;           // the parameter, or what a Choice, Text, asset or Layer field says
        [[nodiscard]] Vec4 at(f32 t) const;  // of a curve
    };

    struct FieldInfo
    {
        std::string_view name, label;
        FieldType type{ FieldType::Number };
        Value initial{};
        f32 low{ 0.0f }, high{ 0.0f }, speed{ 0.01f };
        std::string_view tooltip{};
        std::string_view choices{};  // "Glow|Smoke"
    };

    struct BlockInfo
    {
        std::string_view name, label;
        Stage stage{ Stage::Start };
        std::vector<FieldInfo> fields;
        std::string_view code;      // HLSL; $name stands for a field
        std::string_view tooltip{};
        std::string_view group{};   // only one block of a group counts: the last one
    };
    [[nodiscard]] std::span<const BlockInfo> blockInfos();
    [[nodiscard]] const BlockInfo* blockInfo(std::string_view name);

    struct Block
    {
        const BlockInfo* info{ nullptr };
        bool on{ true };
        std::vector<Value> values;  // like info->fields
        [[nodiscard]] const Value& operator[](std::string_view field) const;
        [[nodiscard]] Value& operator[](std::string_view field) { return const_cast<Value&>(static_cast<const Block&>(*this)[field]); }
    };
    [[nodiscard]] Block makeBlock(std::string_view name);

    struct Layer
    {
        std::string name{ "Layer" };
        bool on{ true };
        u32 most{ 1024 };           // particles at once
        std::vector<Block> blocks;
        [[nodiscard]] const Block* find(std::string_view block) const;  // the last one that is on
    };

    struct Parameter { std::string name; FieldType type{ FieldType::Number }; Vec4 value{ 1, 1, 1, 1 }; };

    struct Effect
    {
        f32 duration{ 2.0f };       // s; of one round
        bool loops{ true };
        f32 prewarm{ 0.0f };        // s that have passed when it appears
        f32 range{ 0.0f };          // m from the camera; 0: everywhere
        // T26.13: what gamepads feel when a round begins (World/Vibration.h)
        f32 feltLow{ 0.0f }, feltHigh{ 0.0f }, feltSeconds{ 0.35f }, feltRadius{ 20.0f };
        std::vector<Parameter> parameters;
        std::vector<Layer> layers;
        [[nodiscard]] const Parameter* parameter(std::string_view name) const;
    };

    [[nodiscard]] std::optional<Effect> readEffect(const std::string& json, std::string& error);
    [[nodiscard]] std::string writeEffect(const Effect& effect);

    // What a layer became. The code depends on the blocks and the kinds of their values, not on numbers.
    struct Program
    {
        struct Slot { u16 block{ 0 }, field{ 0 }; u32 first{ 0 }; bool overLife{ false }; };
        std::string code;           // empty: a strip, which the CPU makes
        u64 hash{ 0 };
        std::vector<Slot> slots;
        u32 size{ kFirstValue };    // Vec4s
    };
    [[nodiscard]] Program compileLayer(const Layer& layer);

    using ParameterOf = std::function<Vec4(const std::string&)>;
    // The numbers for the shader, without the first kFirstValue. `time`: 0..1 of the round.
    void fillValues(const Layer& layer, const Program& program, const ParameterOf& parameter, f32 time, std::vector<Vec4>& out);
    // The fixed features of the particle system (drawing, collision, light, fog, events) as a component. `next` is the layer of the events, -1: none.
    [[nodiscard]] world::ParticleEmitterComponent lowerLayer(const Effect& effect, const Layer& layer, content::AssetDatabase* assets, i32& next);
    [[nodiscard]] f32 longestLife(const Layer& layer, const ParameterOf& parameter);

    // ---- the running ones ----------------------------------------------------------------------------------------------------
    struct LayerState
    {
        world::ParticleEmitterComponent emitter;  // what the particle system gets
        std::vector<Vec4> values;
        std::shared_ptr<const Program> program;
        bool ready{ false };        // the particle system has its shader
        // While a changed layer is compiled the last one that worked goes on.
        std::shared_ptr<const Program> before;
        std::shared_ptr<const Effect> beforeOf;
        std::vector<Vec4> beforeValues;
        u32 most{ 0 };
        i32 next{ -1 };             // layer that gets its events
        bool on{ true }, strip{ false }, receives{ false };
        f32 carry{ 0.0f }, metres{ 0.0f }, quiet{ 1e6f }, life{ 1.0f }, perSecond{ 0.0f }, trail{ 0.4f };
        Vec3 moved{};               // since the particles were made last
    };
    struct EffectState
    {
        u64 effect{ 0 };
        std::shared_ptr<const Effect> doc;
        u32 revision{ 0 };
        std::string valuesText;
        std::vector<std::pair<std::string, Vec4>> values;
        std::vector<LayerState> layers;
        f32 time{ 0.0f };
        u32 seed{ 1 }, generation{ 0 };  // generation: a new one starts without the old particles
        DVec3 at{};
        Vec3 speed{};
        bool placed{ false }, ended{ false }, felt{ false };
        f32 prewarm{ 0.0f }, scale{ 1.0f };
    };

    // Time, bursts and values of all effects. With `remove` those go that are over and are to go: only in a game that runs.
    void updateEffects(world::Scene& scene, content::AssetDatabase& assets, f32 dt, bool remove, std::span<const DVec3> viewers = {});  // viewers: where somebody looks from; none: everywhere

    // Values of one entity: "size=2;color=1 0.5 0".
    [[nodiscard]] std::vector<std::pair<std::string, Vec4>> readEffectValues(std::string_view text);
    void setEffectValue(world::EffectComponent& effect, std::string_view name, const Vec4& value);

    [[nodiscard]] u64 loadEffectFile(content::AssetDatabase& assets, const std::string& path);
    [[nodiscard]] bool updateEffectAsset(content::AssetDatabase& assets, u64 id, const std::string& json, std::string& error);
    // An entity that plays the effect once and goes. Of an effect that loops it stays.
    ecs::EntityId playEffect(world::Scene& scene, u64 effect, const DVec3& at, const Quat& turn = Quat::identity(), ecs::EntityId parent = ecs::kNullEntity, f32 scale = 1.0f);

    // The four effects of Content/Effects as they are made (T25.5): fire, smoke, sparks, a magic hit.
    [[nodiscard]] Effect sampleEffect(std::string_view name);
    [[nodiscard]] Layer everyBlock();  // for the self-test: values of every kind
    [[nodiscard]] std::string checkEffects(content::AssetDatabase& assets);
}
