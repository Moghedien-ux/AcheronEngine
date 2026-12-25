// T21.3: compiled into the game module only (see CMakeLists.txt), not into the engine library.
#include <Acheron/Entity/GameModule.h>

extern "C" __declspec(dllexport) bool acheronModuleLoad(acheron::entity::ModuleHost& host)
{
    using namespace acheron;
    if (host.abi != entity::moduleAbi()) return false;
    Logger::share(host.logger);
    reflect::TypeRegistry::share(host.types);
    entity::LogicRegistry::share(host.logic);
    ecs::ComponentNumbers::share(host.components);
    for (const auto add : entity::ModuleLogic::all()) add(*host.added);
    return true;
}
