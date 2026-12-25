#pragma once
// =====================================================================================
// Game code in C++ (T21.3): everything in the folder Game/ becomes GameModule.dll. The editor loads a copy of it, notices when
// it was built again, loads the new one and exchanges the logic of the running entities; hidden reflected fields are their
// state and stay. A packaged game loads the GameModule.dll next to it.
//
//   #include <Acheron/Entity/GameModule.h>
//   class Lamp final : public acheron::entity::EntityLogic
//   {
//   public:
//       void update(acheron::entity::EntityContext& ctx, acheron::f32 dt) override { ... }
//       acheron::f32 speed{ 1.0f };   // property of every class whose logic is "Lamp"
//       acheron::f32 m_phase{ 0.0f }; // state
//   };
//   ACHERON_LOGIC(Lamp, "Lamp", .field("speed", &Lamp::speed).range(0, 10).field("phase", &Lamp::m_phase).hidden())
//
// The module links the engine library itself. What there may only be one of (registries, log, component numbers) belongs to the
// program that loads it.
// =====================================================================================

#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace acheron::entity
{
    struct ModuleHost
    {
        u64 abi{ 0 };
        Logger* logger{ nullptr };
        reflect::TypeRegistry* types{ nullptr };
        LogicRegistry* logic{ nullptr };
        ecs::ComponentNumbers* components{ nullptr };
        std::vector<std::string>* added{ nullptr };  // out: names of the logic
    };

    // Differs when the module and the program were built from different versions of the engine or with different compilers.
    [[nodiscard]] u64 moduleAbi() noexcept;

    struct ModuleLogic
    {
        ModuleLogic(void (*add)(std::vector<std::string>&)) { all().push_back(add); }
        static std::vector<void (*)(std::vector<std::string>&)>& all();
    };

    [[nodiscard]] std::string moduleTemplate(const std::string& className);  // a new .cpp file for Game/

    // Loads the module and watches its file.
    class GameModule : NonCopyable
    {
    public:
        // `cacheDir`: where copies are made, so that the file itself can be written again; empty = load the file itself.
        void watch(std::filesystem::path file, std::filesystem::path cacheDir);
        // Loads the module when its file is new and complete. True: `changed` has the names of its logic, also of what is gone;
        // for each call ClassLibrary::forgetLogic, then refresh the scene.
        bool poll(std::vector<std::string>& changed);
        [[nodiscard]] const std::vector<std::string>& logic() const noexcept { return m_logic; }
        [[nodiscard]] u32 version() const noexcept { return m_version; }  // how often it was loaded

    private:
        std::filesystem::path m_file, m_cacheDir;
        std::filesystem::file_time_type m_loaded{}, m_seen{};
        std::vector<std::string> m_logic;
        u32 m_version{ 0 };
    };
}

#define ACHERON_LOGIC(Type, logicName, ...)                                                                                             \
    static const ::acheron::entity::ModuleLogic s_moduleLogic_##Type{ [](std::vector<std::string>& added) {                              \
        ::acheron::entity::LogicRegistry::instance().add<Type>(logicName, ::acheron::reflect::TypeBuilder<Type>(logicName, logicName)    \
            __VA_ARGS__ .build());                                                                                                      \
        added.push_back(logicName);                                                                                                     \
    } };
