#pragma once
// =====================================================================================
// Prefab — reusable entity hierarchy templates (.achprefab JSON) with instantiation,
// override propagation (Apply to Prefab), Revert to Prefab, and Unpack.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <string>

namespace acheron::world
{
    struct BuiltinPrefabIds
    {
        u64 torchPillar{ 0 };
        u64 physicsCrate{ 0 };
    };

    BuiltinPrefabIds registerBuiltinPrefabs(content::AssetDatabase& assets);

    // Loads a .achprefab file from disk into AssetDatabase.
    u64 loadPrefabFile(content::AssetDatabase& assets, const std::string& diskPath);

    // Creates a prefab asset from an existing entity subtree, optionally writes .achprefab to disk,
    // and links the source entity to the newly created prefab.
    u64 createPrefabFromEntity(Scene& scene, ecs::EntityId entity, content::AssetDatabase& assets,
                               const std::string& name, const std::string& optionalDiskPath = "");

    // Instantiates a prefab asset into the scene with fresh UUIDs and PrefabComponent linkage.
    ecs::EntityId instantiatePrefab(Scene& scene, content::AssetDatabase& assets, u64 prefabId,
                                    const DVec3& worldPos = {}, ecs::EntityId parent = ecs::kNullEntity);

    // Walks up the hierarchy to find the root entity carrying PrefabComponent::isRoot.
    [[nodiscard]] ecs::EntityId findPrefabRoot(const Scene& scene, ecs::EntityId e);

    // Updates the PrefabAsset from an instance root and propagates changes to all other instances
    // in the scene while preserving each instance's world transform and root name.
    bool applyPrefabOverrides(Scene& scene, ecs::EntityId instanceRoot, content::AssetDatabase& assets);

    // Reverts an instance back to the PrefabAsset definition while preserving its root transform.
    ecs::EntityId revertPrefabInstance(Scene& scene, ecs::EntityId instanceRoot, content::AssetDatabase& assets);

    // Breaks prefab linkage on an instance root and all of its descendants.
    void unpackPrefab(Scene& scene, ecs::EntityId instanceRoot);
}
