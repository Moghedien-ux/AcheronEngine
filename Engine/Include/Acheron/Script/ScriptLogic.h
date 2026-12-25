#pragma once
// AcheronScript for entity classes (T21.3): a class whose logic is the path of a .achscript file. The language is described in
// Docs/Gameplay/Phase21.md.
#include <Acheron/Core/Json.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Script/LogicGraph.h>
#include <Acheron/Script/ScriptValue.h>
#include <functional>
#include <string>
#include <string_view>

namespace acheron::script
{
    inline constexpr std::string_view kScriptExtension = ".achscript";
    [[nodiscard]] inline bool isScriptPath(std::string_view logic) { return logic.ends_with(kScriptExtension) || logic.ends_with(kGraphExtension); }

    // The properties a script declares, as in a class file. False when it cannot be read.
    bool scriptProperties(const std::string& source, JsonValue::Array& out, std::string& error);

    // Compiles the scripts of a class with those of its parents; kept with the class. False with the reason in `error`.
    bool compileClass(content::AssetDatabase& assets, const entity::EntityClass& cls, std::string& error);

    // The logic of script number `layer` of the class, on top of `below` (the logic of a parent class, may be null).
    // Null when the class does not compile (told once).
    std::unique_ptr<entity::EntityLogic> makeScriptLogic(content::AssetDatabase& assets, const std::shared_ptr<const entity::EntityClass>& cls,
                                                         u32 layer, entity::EntityLogic* below);

    // A variable of the scripts of an entity, null if there is none. For debugging and tests.
    [[nodiscard]] const Value* scriptVariable(const entity::EntityRuntime& runtime, ecs::EntityId e, std::string_view name);

    // What a graph of a class did last in an entity: its nodes with the time they ran at, its outputs with their last value.
    struct GraphTrace
    {
        f64 now{ 0.0 };
        std::map<u32, f64> nodes;
        std::map<std::pair<u32, std::string>, std::pair<std::string, f64>> values;
    };
    // False when the entity does not run this graph, or its program is not watched.
    bool graphTrace(const entity::EntityRuntime& runtime, ecs::EntityId e, std::string_view path, GraphTrace& out);

    // T25.8: what a script's call means to the other computers of a game.
    enum class NetKind : u8
    {
        None,     // nothing, or it changes something that is sent anyway
        Changes,  // the entity it is about, which may be one that is not sent yet
        Seen,     // it is seen or heard for a moment: whoever is near does it, too, and nobody when it comes late
        Kept,     // the same, and it must not be missed
        Screen    // it is for the screen of one player, if a player's character does it
    };
    [[nodiscard]] NetKind netKind(u32 native);
    [[nodiscard]] bool onlyServer(u32 native);  // levels, saved games and time are the server's business
    [[nodiscard]] u64 nativesHash();  // the numbers mean the same
    // Calls it as a script of `self` would. False when it cannot.
    bool runNative(entity::EntityRuntime& runtime, world::Scene& scene, content::AssetDatabase& assets, u32 native, ecs::EntityId self, std::vector<Value> args);

    struct ScriptStats { u64 runs{ 0 }, instructions{ 0 }; u32 errors{ 0 }; };
    [[nodiscard]] ScriptStats& scriptStats();  // since the program started

    // The first lines of a new script for a class.
    [[nodiscard]] std::string scriptTemplate(const std::string& className);

    void checkScripts(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& check);
    void checkLibrary(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& check);  // T21.5: Content/Classes/Library
}
