#pragma once
// One expression of AcheronScript, "health < 20 ? 1 : 0.4", that somebody outside of a script asks for again and again: the
// bindings of an interface (T24.4). The same parser, operators and functions as scripts.
#include <Acheron/Script/ScriptValue.h>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }
namespace acheron::entity { class EntityRuntime; }
namespace acheron::platform { struct InputState; }
namespace acheron::world { class Scene; }

namespace acheron::script
{
    class Expression
    {
    public:
        struct Code;  // may be used by several
        // `inputs`: names in the text that set() gives values to. Null with the reason in `error`.
        static std::shared_ptr<const Code> compile(std::string_view text, std::span<const std::string> inputs, std::string& error);
        [[nodiscard]] static bool calls(const Code& code) noexcept;  // it calls functions, so its value can change by itself

        // The names in a text that are neither functions nor words of the language, for `inputs`. With `dotted` also names like
        // "key.gold"; the text then gets others for them, input by input.
        [[nodiscard]] static std::vector<std::string> names(std::string_view text, std::string* dotted = nullptr);

        explicit Expression(std::shared_ptr<const Code> code);
        ~Expression();

        struct Around { world::Scene* scene{ nullptr }; content::AssetDatabase* assets{ nullptr }; entity::EntityRuntime* entities{ nullptr }; const platform::InputState* input{ nullptr }; f64 time{ 0.0 }; ecs::EntityId self{}; };
        void set(u32 input, const Value& value);
        bool evaluate(const Around& around, Value& result);  // false: see error()
        [[nodiscard]] std::string error() const;

    private:
        struct State;
        std::unique_ptr<State> m;
    };
}
