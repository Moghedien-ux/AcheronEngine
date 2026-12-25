#pragma once
#include <Acheron/Core/Types.h>
#include <functional>

namespace acheron::content { class AssetDatabase; }
namespace acheron::world { class Scene; }

namespace acheron::entity
{
    // T21.1 self-test: calls check(ok, what) for each part.
    void checkEntityClasses(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& check);
    // --entity-bench: a square field of `count` instances of one class with a little logic, 10 m apart.
    void spawnBenchEntities(world::Scene& scene, content::AssetDatabase& assets, u32 count, bool script = false);
}
