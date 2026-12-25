#include <Acheron/AI/Navigation.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Renderer/DebugRenderer.h>
#include <Acheron/Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <queue>

namespace acheron
{
    void NavGrid::bake(const Scene& scene)
    {
        walkable.assign(static_cast<usize>(cellsX) * cellsZ, 1);
        cellY.assign(static_cast<usize>(cellsX) * cellsZ, scene.environment().groundPlaneY);

        const f32 minNormalY = std::cos(maxWalkableSlopeDeg * kDegToRad);
        const f32 waterY     = scene.environment().waterLevel;
        const auto& landscape = scene.landscape();

        // Collect static obstacle AABBs (columns, boulders, walls — skip terrain/water/triggers)
        std::vector<AABB> obstacles;
        scene.registry().each<ecs::TransformComponent, ecs::ColliderComponent>(
            [&](ecs::EntityId e, const auto& tr, const auto& col) {
                if (col.isTrigger) return;
                const auto* rb = scene.registry().tryGet<ecs::RigidBodyComponent>(e);
                if (!rb || rb->type != ecs::BodyType::Static) return;
                const auto* tag = scene.registry().tryGet<ecs::TagComponent>(e);
                if (tag && (tag->name.find("Floor") != std::string::npos || tag->name.find("Terrain") != std::string::npos || tag->name.find("Landscape") != std::string::npos))
                    return;

                const Vec3 c = tr.worldPosition + tr.worldRotation.rotate(col.offset * tr.worldScale);
                Vec3 ext = col.halfExtents * tr.worldScale;
                if (col.shape == ecs::ColliderShape::Sphere || col.shape == ecs::ColliderShape::Capsule)
                {
                    const f32 r = col.radius * (std::max)(std::abs(tr.worldScale.x), std::abs(tr.worldScale.z));
                    ext = { r, r + col.height * 0.5f, r };
                }
                // Pad by agent radius (0.55m)
                ext.x += 0.55f; ext.z += 0.55f;
                obstacles.push_back({ c - ext, c + ext });
            });

        for (u32 cz = 0; cz < cellsZ; ++cz)
        {
            for (u32 cx = 0; cx < cellsX; ++cx)
            {
                const usize idx = static_cast<usize>(cz) * cellsX + cx;
                const f32 wx = originXZ.x + (static_cast<f32>(cx) + 0.5f) * cellSize;
                const f32 wz = originXZ.y + (static_cast<f32>(cz) + 0.5f) * cellSize;

                f32 y = scene.environment().groundPlaneY;
                Vec3 n = Vec3::unitY();
                if (landscape.active)
                {
                    y = landscape.sampleHeight(wx, wz);
                    n = landscape.sampleNormal(wx, wz);
                }
                cellY[idx] = y;

                // Reject deep water & steep cliffs
                if (landscape.active && (y < waterY + 0.25f || n.y < minNormalY))
                {
                    walkable[idx] = 0;
                    continue;
                }

                // Reject cells overlapping static obstacle columns/boulders
                for (const auto& box : obstacles)
                {
                    if (wx >= box.min.x && wx <= box.max.x && wz >= box.min.z && wz <= box.max.z &&
                        y + 1.8f >= box.min.y && y <= box.max.y)
                    {
                        walkable[idx] = 0;
                        break;
                    }
                }
            }
        }
        baked = true;
    }

    bool NavGrid::isCellWalkable(i32 cx, i32 cz) const noexcept
    {
        if (cx < 0 || cz < 0 || cx >= static_cast<i32>(cellsX) || cz >= static_cast<i32>(cellsZ)) return false;
        return walkable[static_cast<usize>(cz) * cellsX + static_cast<usize>(cx)] != 0;
    }

    Vec3 NavGrid::cellCenter(i32 cx, i32 cz) const noexcept
    {
        const i32 clx = std::clamp(cx, 0, static_cast<i32>(cellsX - 1));
        const i32 clz = std::clamp(cz, 0, static_cast<i32>(cellsZ - 1));
        const usize idx = static_cast<usize>(clz) * cellsX + static_cast<usize>(clx);
        return {
            originXZ.x + (static_cast<f32>(clx) + 0.5f) * cellSize,
            idx < cellY.size() ? cellY[idx] : 0.0f,
            originXZ.y + (static_cast<f32>(clz) + 0.5f) * cellSize
        };
    }

    std::vector<Vec3> NavGrid::findPath(const Vec3& startWorld, const Vec3& goalWorld) const
    {
        if (!baked || walkable.empty()) return { goalWorld };

        auto worldToCell = [&](const Vec3& p) -> std::pair<i32, i32> {
            return {
                std::clamp(static_cast<i32>(std::floor((p.x - originXZ.x) / cellSize)), 0, static_cast<i32>(cellsX - 1)),
                std::clamp(static_cast<i32>(std::floor((p.z - originXZ.y) / cellSize)), 0, static_cast<i32>(cellsZ - 1))
            };
        };

        auto [sx, sz] = worldToCell(startWorld);
        auto [gx, gz] = worldToCell(goalWorld);

        // Snap start/goal to nearest walkable cell if slightly inside obstacle
        auto snapWalkable = [&](i32& x, i32& z) {
            if (isCellWalkable(x, z)) return;
            for (i32 rad = 1; rad <= 4; ++rad)
            {
                for (i32 dz = -rad; dz <= rad; ++dz)
                {
                    for (i32 dx = -rad; dx <= rad; ++dx)
                    {
                        if (isCellWalkable(x + dx, z + dz)) { x += dx; z += dz; return; }
                    }
                }
            }
        };
        snapWalkable(sx, sz);
        snapWalkable(gx, gz);

        if (sx == gx && sz == gz) return { goalWorld };

        const usize total = static_cast<usize>(cellsX) * cellsZ;
        std::vector<f32> gScore(total, 1e9f);
        std::vector<i32> cameFrom(total, -1);
        std::vector<u8> closed(total, 0);

        auto idxOf = [&](i32 x, i32 z) -> i32 { return z * static_cast<i32>(cellsX) + x; };
        auto heuristic = [&](i32 x, i32 z) -> f32 {
            const f32 dx = static_cast<f32>(x - gx), dz = static_cast<f32>(z - gz);
            return std::sqrt(dx * dx + dz * dz);
        };

        struct OpenNode { f32 f; i32 idx; bool operator>(const OpenNode& o) const noexcept { return f > o.f; } };
        std::priority_queue<OpenNode, std::vector<OpenNode>, std::greater<OpenNode>> open;

        const i32 startIdx = idxOf(sx, sz);
        const i32 goalIdx  = idxOf(gx, gz);
        gScore[static_cast<usize>(startIdx)] = 0.0f;
        open.push({ heuristic(sx, sz), startIdx });

        static constexpr i32 kDx[8] = { 1, -1, 0, 0,  1, -1,  1, -1 };
        static constexpr i32 kDz[8] = { 0,  0, 1,-1,  1,  1, -1, -1 };
        static constexpr f32 kCost[8] = { 1, 1, 1, 1, 1.4142f, 1.4142f, 1.4142f, 1.4142f };

        bool found = false;
        while (!open.empty())
        {
            const i32 cur = open.top().idx;
            open.pop();
            if (cur == goalIdx) { found = true; break; }
            if (closed[static_cast<usize>(cur)]) continue;
            closed[static_cast<usize>(cur)] = 1;

            const i32 cx = cur % static_cast<i32>(cellsX);
            const i32 cz = cur / static_cast<i32>(cellsX);

            for (int d = 0; d < 8; ++d)
            {
                const i32 nx = cx + kDx[d];
                const i32 nz = cz + kDz[d];
                if (!isCellWalkable(nx, nz)) continue;
                // Prevent diagonal corner cutting
                if (d >= 4 && (!isCellWalkable(cx + kDx[d], cz) || !isCellWalkable(cx, cz + kDz[d]))) continue;

                const i32 nIdx = idxOf(nx, nz);
                if (closed[static_cast<usize>(nIdx)]) continue;

                const f32 tentG = gScore[static_cast<usize>(cur)] + kCost[d];
                if (tentG < gScore[static_cast<usize>(nIdx)])
                {
                    cameFrom[static_cast<usize>(nIdx)] = cur;
                    gScore[static_cast<usize>(nIdx)] = tentG;
                    open.push({ tentG + heuristic(nx, nz), nIdx });
                }
            }
        }

        if (!found) return { goalWorld };

        std::vector<Vec3> path;
        for (i32 c = goalIdx; c != -1 && c != startIdx; c = cameFrom[static_cast<usize>(c)])
        {
            const i32 cx = c % static_cast<i32>(cellsX);
            const i32 cz = c / static_cast<i32>(cellsX);
            path.push_back(cellCenter(cx, cz));
        }
        std::reverse(path.begin(), path.end());
        if (!path.empty()) path.back() = { goalWorld.x, path.back().y, goalWorld.z };
        return path;
    }

    void NavGrid::drawDebug(DebugRenderer& debug) const
    {
        if (!baked || !showDebugOverlay) return;
        for (u32 cz = 0; cz < cellsZ; cz += 2)
        {
            for (u32 cx = 0; cx < cellsX; cx += 2)
            {
                const Vec3 c = cellCenter(static_cast<i32>(cx), static_cast<i32>(cz)) + Vec3{ 0, 0.08f, 0 };
                const bool ok = isCellWalkable(static_cast<i32>(cx), static_cast<i32>(cz));
                const Vec4 col = ok ? Vec4{ 0.12f, 0.88f, 0.55f, 0.45f } : Vec4{ 0.92f, 0.22f, 0.18f, 0.45f };
                const f32 h = cellSize * 0.42f;
                debug.drawLine(c + Vec3{-h,0,-h}, c + Vec3{ h,0,-h}, col, false);
                debug.drawLine(c + Vec3{ h,0,-h}, c + Vec3{ h,0, h}, col, false);
                debug.drawLine(c + Vec3{ h,0, h}, c + Vec3{-h,0, h}, col, false);
                debug.drawLine(c + Vec3{-h,0, h}, c + Vec3{-h,0,-h}, col, false);
            }
        }
    }
}
