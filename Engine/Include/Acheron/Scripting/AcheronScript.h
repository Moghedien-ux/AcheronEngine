#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    class Scene;
    class AssetManager;
    class AudioEngine;
    class Input;

    struct ScriptValue
    {
        enum class Kind : u8 { Null = 0, Number, Bool, String };
        Kind kind{ Kind::Null };
        f64 number{ 0.0 };
        bool boolean{ false };
        std::string text;

        static ScriptValue makeNull() noexcept { return {}; }
        static ScriptValue makeNumber(f64 v) noexcept { ScriptValue r; r.kind = Kind::Number; r.number = v; return r; }
        static ScriptValue makeBool(bool b) noexcept { ScriptValue r; r.kind = Kind::Bool; r.boolean = b; return r; }
        static ScriptValue makeString(std::string s) { ScriptValue r; r.kind = Kind::String; r.text = std::move(s); return r; }

        [[nodiscard]] f64 asNumber() const noexcept
        {
            if (kind == Kind::Number) return number;
            if (kind == Kind::Bool) return boolean ? 1.0 : 0.0;
            return 0.0;
        }
        [[nodiscard]] f32 asFloat() const noexcept { return static_cast<f32>(asNumber()); }
        [[nodiscard]] bool asBool() const noexcept
        {
            if (kind == Kind::Bool) return boolean;
            if (kind == Kind::Number) return number != 0.0;
            if (kind == Kind::String) return !text.empty();
            return false;
        }
        [[nodiscard]] std::string toString() const;
    };

    struct ScriptHostContext
    {
        Scene* scene{ nullptr };
        AssetManager* assets{ nullptr };
        AudioEngine* audio{ nullptr };
        const Input* input{ nullptr };
        ecs::EntityId self{ ecs::kNullEntity };
        f32 elapsedTime{ 0.0f };
        f32 deltaTime{ 0.0f };
        std::function<void(const std::string&)> onBanner;
        std::function<void(i32)> onAddScore;
    };

    // Embedded Hot-Reloadable AcheronScript (.achs) Compiler & Runtime VM
    class AcheronScriptVM final
    {
    public:
        struct Program; // Opaque AST representation

        AcheronScriptVM();
        ~AcheronScriptVM();

        // Compiles AcheronScript source into an AST and evaluates top-level var declarations
        Result<void> compile(const std::string& source, const std::string& debugName = "Script.achs");
        void resetState();

        [[nodiscard]] bool isCompiled() const noexcept { return m_program != nullptr; }
        [[nodiscard]] bool hasFunction(const std::string& fnName) const;
        [[nodiscard]] const std::string& lastError() const noexcept { return m_lastError; }
        [[nodiscard]] const std::string& sourceName() const noexcept { return m_sourceName; }

        // Calls an exported script function such as onStart() or onUpdate(dt)
        Result<ScriptValue> callFunction(
            const std::string& fnName,
            const std::vector<ScriptValue>& args,
            ScriptHostContext& host);

        [[nodiscard]] const std::unordered_map<std::string, ScriptValue>& globals() const noexcept { return m_globals; }

    private:
        std::shared_ptr<Program> m_program;
        std::unordered_map<std::string, ScriptValue> m_globals;
        std::string m_sourceName;
        std::string m_lastError;
    };
}
