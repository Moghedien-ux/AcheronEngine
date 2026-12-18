#include <Acheron/World/WorldPartition.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace acheron
{
    namespace
    {
        [[nodiscard]] u64 packCellKey(i32 cx, i32 cz) noexcept
        {
            return (static_cast<u64>(static_cast<u32>(cx)) << 32) | static_cast<u64>(static_cast<u32>(cz));
        }

        [[nodiscard]] bool shouldExcludeFromStreaming(const ecs::Registry& reg, ecs::EntityId e)
        {
            // Never stream out cameras, landscape terrain, water planes, playable avatars, or active NPCs/lights
            if (reg.has<ecs::CameraComponent>(e)) return true;
            if (reg.has<ecs::VesselComponent>(e)) return true;
            if (reg.has<ecs::NavAgentComponent>(e)) return true;
            if (reg.has<ecs::LightComponent>(e)) return true;
            if (reg.has<ecs::ObjectiveComponent>(e)) return true;
            if (const auto* tag = reg.tryGet<ecs::TagComponent>(e))
            {
                if (tag->name.find("Terrain") != std::string::npos ||
                    tag->name.find("Ground")  != std::string::npos ||
                    tag->name.find("Water")   != std::string::npos ||
                    tag->name.find("Sky")     != std::string::npos)
                {
                    return true;
                }
            }
            return false;
        }
    }

    void WorldPartitionSystem::assignCells(Scene& scene, f32 cellSize)
    {
        m_cellSize = (std::max)(4.0f, cellSize);
        auto& reg = scene.registry();
        std::unordered_set<u64> uniqueCells;

        reg.each<ecs::TransformComponent, ecs::MeshRendererComponent>(
            [&](ecs::EntityId e, const ecs::TransformComponent& tr, const ecs::MeshRendererComponent&) {
                if (shouldExcludeFromStreaming(reg, e)) return;

                const i32 cx = static_cast<i32>(std::floor(tr.worldPosition.x / m_cellSize));
                const i32 cz = static_cast<i32>(std::floor(tr.worldPosition.z / m_cellSize));
                uniqueCells.insert(packCellKey(cx, cz));

                if (auto* existing = reg.tryGet<ecs::WorldStreamCellComponent>(e))
                {
                    existing->cellX = cx;
                    existing->cellZ = cz;
                    existing->streamedIn = true;
                }
                else
                {
                    ecs::WorldStreamCellComponent cell{};
                    cell.cellX = cx;
                    cell.cellZ = cz;
                    cell.lod0Dist = 220.0f;
                    cell.lod1Dist = 520.0f;
                    cell.cullDist = m_streamRadius;
                    cell.streamedIn = true;
                    cell.activeLod = 0;
                    reg.emplace<ecs::WorldStreamCellComponent>(e, cell);
                }
            });

        m_stats.cellSize   = m_cellSize;
        m_stats.totalCells = static_cast<u32>(uniqueCells.size());
    }

    void WorldPartitionSystem::update(Scene& scene, const Vec3& focusPos, f32 streamRadius)
    {
        if (streamRadius > 0.0f) m_streamRadius = streamRadius;

        WorldPartitionStats next{};
        next.cellSize     = m_cellSize;
        next.streamRadius = m_streamRadius;
        next.focusCellX   = static_cast<i32>(std::floor(focusPos.x / m_cellSize));
        next.focusCellZ   = static_cast<i32>(std::floor(focusPos.z / m_cellSize));

        std::unordered_set<u64> allCells;
        std::unordered_set<u64> activeCells;

        auto& reg = scene.registry();
        reg.each<ecs::TransformComponent, ecs::WorldStreamCellComponent>(
            [&](ecs::EntityId, const ecs::TransformComponent& tr, ecs::WorldStreamCellComponent& wsc) {
                wsc.cellX = static_cast<i32>(std::floor(tr.worldPosition.x / m_cellSize));
                wsc.cellZ = static_cast<i32>(std::floor(tr.worldPosition.z / m_cellSize));
                const u64 key = packCellKey(wsc.cellX, wsc.cellZ);
                allCells.insert(key);

                if (!m_enabled)
                {
                    wsc.streamedIn = true;
                    wsc.activeLod  = 0;
                    activeCells.insert(key);
                    ++next.streamedInEntities;
                    ++next.lod0Count;
                    return;
                }

                const f32 dx = tr.worldPosition.x - focusPos.x;
                const f32 dz = tr.worldPosition.z - focusPos.z;
                const f32 distSq = dx * dx + dz * dz;
                const f32 effectiveCull = (std::min)(m_streamRadius, (std::max)(wsc.cullDist, m_streamRadius * 0.5f));
                const f32 dist = std::sqrt(distSq);

                if (dist > effectiveCull)
                {
                    wsc.streamedIn = false;
                    wsc.activeLod  = 2;
                    ++next.culledEntities;
                }
                else
                {
                    wsc.streamedIn = true;
                    activeCells.insert(key);
                    ++next.streamedInEntities;

                    const f32 effectiveLod0 = (std::min)(wsc.lod0Dist, effectiveCull * 0.40f);
                    const f32 effectiveLod1 = (std::min)(wsc.lod1Dist, effectiveCull * 0.85f);

                    if (dist <= effectiveLod0)
                    {
                        wsc.activeLod = 0;
                        ++next.lod0Count;
                    }
                    else if (dist <= effectiveLod1)
                    {
                        wsc.activeLod = 1;
                        ++next.lod1Count;
                    }
                    else
                    {
                        wsc.activeLod = 2;
                        ++next.lod2Count;
                    }
                }
            });

        next.totalCells  = static_cast<u32>(allCells.size());
        next.activeCells = static_cast<u32>(activeCells.size());
        m_stats = next;
    }
}
