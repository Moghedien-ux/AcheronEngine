#include <Acheron/Entity/GameModule.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <format>
#include <fstream>
#include <Windows.h>

namespace acheron::entity
{
    std::vector<void (*)(std::vector<std::string>&)>& ModuleLogic::all()
    {
        static std::vector<void (*)(std::vector<std::string>&)> s;
        return s;
    }

    u64 moduleAbi() noexcept
    {
        constexpr u64 kParts[] = {
            1, _MSC_FULL_VER, _ITERATOR_DEBUG_LEVEL, sizeof(EntityRuntime), sizeof(EntityLogic), sizeof(EntityContext), sizeof(EntityClass), sizeof(ClassInstanceComponent),
            sizeof(world::Scene), sizeof(content::AssetDatabase), sizeof(reflect::TypeInfo), sizeof(reflect::FieldInfo), sizeof(ecs::Registry), sizeof(Logger),
            sizeof(world::TransformComponent), sizeof(world::MeshRendererComponent), sizeof(world::LightComponent), sizeof(world::RigidBodyComponent),
            sizeof(world::SkinnedMeshComponent), sizeof(world::ParticleEmitterComponent), sizeof(world::CharacterControllerComponent), sizeof(world::EnvironmentComponent) };
        u64 h = 0xCBF29CE484222325ull;
        for (const u64 p : kParts) h = (h ^ p) * 0x100000001B3ull;
        return h;
    }

    std::string moduleTemplate(const std::string& className)
    {
        return std::format(R"(// {0}: what every entity of a class with this logic does.
#include <Acheron/Entity/GameModule.h>

using namespace acheron;
using namespace acheron::entity;

class {0}Logic final : public EntityLogic
{{
public:
    void prepare(EntityContext& ctx) override {{ m_interact = ctx.runtime.declareMessage("interact"); }}

    void update(EntityContext& ctx, f32 dt) override
    {{
        turned += speed * dt;
        ctx.transform().rotation = Quat::fromEulerDegrees({{ 0.0f, turned, 0.0f }});
    }}

    void message(EntityContext&, const Message& m) override
    {{
        if (m.type == m_interact) speed = -speed;
    }}

    f32 speed{{ 45.0f }};  // a property of the class
    f32 turned{{ 0.0f }};  // state: hidden, stays when this file is built again

private:
    MessageType m_interact{{ 0 }};
}};

ACHERON_LOGIC({0}Logic, "{0}",
    .field("speed", &{0}Logic::speed, "Speed").range(-360.0f, 360.0f).tooltip("Degrees per second")
    .field("turned", &{0}Logic::turned).hidden())
)", className);
    }

    void GameModule::watch(std::filesystem::path file, std::filesystem::path cacheDir)
    {
        m_file     = std::move(file);
        m_cacheDir = std::move(cacheDir);
        m_loaded   = m_seen = {};
        std::error_code ec;
        // Copies of earlier runs; those another editor still uses cannot be removed.
        if (!m_cacheDir.empty()) for (const auto& f : std::filesystem::directory_iterator(m_cacheDir, ec)) if (f.path().extension() == ".dll") std::filesystem::remove(f.path(), ec);
    }

    bool GameModule::poll(std::vector<std::string>& changed)
    {
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(m_file, ec);
        if (m_file.empty() || ec || time == m_loaded) return false;
        if (m_version > 0 && time != m_seen) { m_seen = time; return false; }  // the linker may still be writing: look again
        std::filesystem::path path = std::filesystem::absolute(m_file, ec);
        if (!m_cacheDir.empty())
        {
            std::filesystem::create_directories(m_cacheDir, ec);
            path = std::filesystem::absolute(m_cacheDir, ec) / std::format("GameModule_{}_{}.dll", GetCurrentProcessId(), m_version + 1);
            if (!std::filesystem::copy_file(m_file, path, std::filesystem::copy_options::overwrite_existing, ec)) return false;  // in use: later
        }
        m_loaded = time;
        const HMODULE dll = LoadLibraryW(path.c_str());
        if (!dll)
        {
            ACH_LOG_WARN("Module", "'{}' cannot be loaded (error {}).", m_file.string(), GetLastError());
            return false;
        }
        using Load = bool (*)(ModuleHost&);
        const auto load = reinterpret_cast<Load>(reinterpret_cast<void*>(GetProcAddress(dll, "acheronModuleLoad")));
        std::vector<std::string> added;
        ModuleHost host{ moduleAbi(), &Logger::instance(), &reflect::TypeRegistry::instance(), &LogicRegistry::instance(), &ecs::ComponentNumbers::instance(), &added };
        if (!load || !load(host))
        {
            ACH_LOG_WARN("Module", "'{}' was built for another version of the engine: build it again.", m_file.string());
            FreeLibrary(dll);
            return false;
        }
        // An older version stays in memory: entities, components and types may still point into it.
        ++m_version;
        changed = added;
        for (const std::string& n : m_logic)
        {
            if (std::find(added.begin(), added.end(), n) != added.end()) continue;
            LogicRegistry::instance().remove(n);
            changed.push_back(n);
        }
        m_logic = std::move(added);
        ACH_LOG_INFO("Module", "{} '{}': {} logic classes", m_version == 1 ? "Loaded" : "Reloaded", m_file.filename().string(), m_logic.size());
        return true;
    }
}
