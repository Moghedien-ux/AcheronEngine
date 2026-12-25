#pragma once
// What scripts can call besides their own functions (T21.3). One table: `f(a, b)` and `a.f(b)` are the same call; a function
// about an entity takes the script's own one when none is given.
#include <Acheron/Script/ScriptValue.h>
#include <span>
#include <string>
#include <string_view>

namespace acheron::script
{
    struct ScriptHost;
    class ScriptInstance;

    struct NativeCall
    {
        ScriptHost& host;
        ScriptInstance& instance;
        ecs::EntityId self;       // the entity it is about
        std::span<Value> args;    // without that entity
        Value result;
        std::string error;
        [[nodiscard]] f64 number(usize i, f64 fallback = 0.0) const { return i < args.size() ? args[i].toNumber(fallback) : fallback; }
        [[nodiscard]] f32 real(usize i, f32 fallback = 0.0f) const { return static_cast<f32>(number(i, fallback)); }
        [[nodiscard]] Vec3 vec(usize i) const { return i < args.size() ? args[i].toVec3() : Vec3{}; }
        [[nodiscard]] std::string text(usize i) const { return i < args.size() ? args[i].toString() : std::string{}; }
    };

    struct Native
    {
        std::string_view name;
        u8 minArgs{ 0 }, maxArgs{ 0 };
        bool entity{ false };
        void (*run)(NativeCall&){ nullptr };
        std::string_view help;  // "clamp(x, low, high)": shown by the editor and used by the graph (T21.4)
    };

    [[nodiscard]] std::span<const Native> natives();
    [[nodiscard]] i32 findNative(std::string_view name);  // -1 = none
    [[nodiscard]] bool isAction(std::string_view native);  // it does something, not only tells something
}
