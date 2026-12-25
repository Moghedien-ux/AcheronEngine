#pragma once
// =====================================================================================
// Scripts of ScriptComponents and the hot reload of all script files. The language itself is
// compiled to bytecode (T21.3, ScriptProgram.h); classes run it through ScriptLogic.h.
// =====================================================================================

#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/World/Scene.h>
#include <memory>
#include <string>
#include <vector>

namespace acheron::script
{
    struct BuiltinScriptIds
    {
        u64 orbit{ 0 };
        u64 bouncer{ 0 };
        u64 beacon{ 0 };
    };

    BuiltinScriptIds registerBuiltinScripts(content::AssetDatabase& assets);
    u64 loadScriptFile(content::AssetDatabase& assets, const std::string& diskPath);

    struct ScriptContext
    {
        world::Scene* scene{ nullptr };
        content::AssetDatabase* assets{ nullptr };
        audio::SpatialAudio* audio{ nullptr };
        const platform::InputState* input{ nullptr };
        f64 playTime{ 0.0 };
        Vec3 cameraForward{ 0, 0, 1 };
    };

    struct ScriptRuntimeStats
    {
        u32 activeScripts{ 0 };
        u32 errorCount{ 0 };
        u32 hotReloads{ 0 };
    };

    class ScriptRuntime : NonCopyable
    {
    public:
        ScriptRuntime();
        ~ScriptRuntime();

        void reset();
        void beginPlay(const ScriptContext& ctx);
        void tick(const ScriptContext& ctx, f32 dt, const std::vector<physics::CollisionEvent>& collisions = {});
        // Reads changed script files again; one that does not parse is reported and stays as it was. Returns their paths: for
        // each call ClassLibrary::forgetLogic, then refresh the scene.
        std::vector<std::string> pollHotReload(content::AssetDatabase& assets);

        // Compile-only syntax check (used by Inspector & self-tests).
        [[nodiscard]] static bool validateSource(const std::string& source, std::string& outError);

        [[nodiscard]] const ScriptRuntimeStats& stats() const noexcept { return m_stats; }

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        ScriptRuntimeStats m_stats{};
    };
}
