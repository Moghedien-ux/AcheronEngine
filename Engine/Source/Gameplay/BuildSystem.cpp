#include <Acheron/Gameplay/BuildSystem.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Renderer/DebugRenderer.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <cmath>

namespace acheron
{
    const char* BuildSystem::pieceLabel(u8 pieceKind) noexcept
    {
        switch (pieceKind % 4)
        {
            case 0: return "Wall";
            case 1: return "Floor";
            case 2: return "Ramp";
            case 3: return "Roof";
            default: return "Wall";
        }
    }

    BuildPreview BuildSystem::computePreview(
        const Vec3& playerPos,
        const Vec3& lookDir,
        u8 pieceKind,
        f32 yawDeg,
        const Scene& scene,
        const ecs::InventoryComponent* inv)
    {
        BuildPreview pv{};
        pv.pieceKind = static_cast<u8>(pieceKind % 4);

        // Project aim point 4.2m forward along horizontal facing direction and snap to 3.2m grid
        Vec3 flatDir{ lookDir.x, 0.0f, lookDir.z };
        if (flatDir.lengthSq() < 1e-4f) flatDir = { 0.0f, 0.0f, 1.0f };
        flatDir = flatDir.normalized();

        const Vec3 rawTarget = playerPos + flatDir * 4.2f;
        const f32 snapX = std::round(rawTarget.x / kGridSize) * kGridSize;
        const f32 snapZ = std::round(rawTarget.z / kGridSize) * kGridSize;
        const f32 groundY = scene.sampleGroundHeight(snapX, snapZ);

        // Snap elevation to nearest 3.0m vertical tier above ground
        const f32 relH = (std::max)(0.0f, (playerPos.y + lookDir.y * 2.5f) - groundY);
        const f32 tierY = groundY + std::floor(relH / kFloorHeight) * kFloorHeight;

        // Quantize yaw to 90-degree increments aligned with player's cardinal facing + manual R rotation
        const f32 facingYawDeg = std::atan2(flatDir.x, flatDir.z) * kRadToDeg;
        const f32 snappedYaw = std::round((facingYawDeg + yawDeg) / 90.0f) * 90.0f;

        switch (pv.pieceKind)
        {
            case 0: // Wall
                pv.pieceName    = "Timber Wall";
                pv.resourceName = "Wood";
                pv.resourceCost = 2;
                pv.materialName = "CarvedLimestone";
                pv.tintColor    = { 0.68f, 0.48f, 0.28f };
                pv.scale        = { kGridSize, kFloorHeight, 0.28f };
                pv.position     = { snapX, tierY + kFloorHeight * 0.5f, snapZ };
                pv.rotation     = Quat::fromEulerDegrees({ 0.0f, snappedYaw, 0.0f });
                break;

            case 1: // Floor
                pv.pieceName    = "Timber Floor";
                pv.resourceName = "Wood";
                pv.resourceCost = 2;
                pv.materialName = "CarvedLimestone";
                pv.tintColor    = { 0.62f, 0.44f, 0.26f };
                pv.scale        = { kGridSize, 0.24f, kGridSize };
                pv.position     = { snapX, tierY + 0.14f, snapZ };
                pv.rotation     = Quat::fromEulerDegrees({ 0.0f, snappedYaw, 0.0f });
                break;

            case 2: // Tactical Ascent Ramp
                pv.pieceName    = "Tactical Ramp";
                pv.resourceName = "Wood";
                pv.resourceCost = 2;
                pv.materialName = "CarvedLimestone";
                pv.tintColor    = { 0.74f, 0.54f, 0.30f };
                pv.scale        = { kGridSize, 0.24f, 4.35f };
                pv.position     = { snapX, tierY + kFloorHeight * 0.44f, snapZ };
                pv.rotation     = (Quat::fromEulerDegrees({ 0.0f, snappedYaw, 0.0f }) *
                                   Quat::fromEulerDegrees({ -36.0f, 0.0f, 0.0f })).normalized();
                break;

            case 3: // Reinforced Stone Roof / Bunker Cap
            default:
                pv.pieceName    = "Stone Bastion Roof";
                pv.resourceName = "Stone";
                pv.resourceCost = 2;
                pv.materialName = "ObsidianBasalt";
                pv.tintColor    = { 0.60f, 0.64f, 0.70f };
                pv.scale        = { kGridSize * 1.04f, 0.42f, kGridSize * 1.04f };
                pv.position     = { snapX, tierY + kFloorHeight, snapZ };
                pv.rotation     = Quat::fromEulerDegrees({ 0.0f, snappedYaw, 0.0f });
                break;
        }

        pv.canAfford = (!inv) || (inv->countOf(pv.resourceName) >= pv.resourceCost);
        return pv;
    }

    void BuildSystem::drawHologram(const BuildPreview& pv, DebugRenderer& debug)
    {
        const Vec4 col = pv.canAfford
            ? Vec4{ 0.18f, 0.92f, 1.0f, 0.95f }
            : Vec4{ 1.0f, 0.22f, 0.24f, 0.95f };

        const Vec3 he = pv.scale * 0.5f;
        Vec3 corners[8] = {
            { -he.x, -he.y, -he.z }, {  he.x, -he.y, -he.z },
            {  he.x,  he.y, -he.z }, { -he.x,  he.y, -he.z },
            { -he.x, -he.y,  he.z }, {  he.x, -he.y,  he.z },
            {  he.x,  he.y,  he.z }, { -he.x,  he.y,  he.z }
        };
        for (auto& c : corners)
        {
            c = pv.position + pv.rotation.rotate(c);
        }

        const int edges[12][2] = {
            {0,1},{1,2},{2,3},{3,0},
            {4,5},{5,6},{6,7},{7,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        for (const auto& e : edges)
        {
            debug.drawLine(corners[e[0]], corners[e[1]], col, true);
        }
        // Structural X-bracing diagonals on front/top face so orientation is unmistakable
        debug.drawLine(corners[0], corners[2], col * 0.75f, true);
        debug.drawLine(corners[1], corners[3], col * 0.75f, true);
        debug.drawLine(corners[4], corners[6], col * 0.75f, true);
    }

    ecs::EntityId BuildSystem::placePiece(
        const BuildPreview& pv,
        Scene& scene,
        AssetManager& assets,
        ecs::InventoryComponent* inv,
        AudioEngine* audio)
    {
        if (inv && !inv->consumeItem(pv.resourceName, pv.resourceCost))
        {
            return ecs::kNullEntity;
        }

        static u32 s_buildCounter = 1;
        const std::string name = "Built_" + std::string(pieceLabel(pv.pieceKind)) + "_" + std::to_string(s_buildCounter++);
        const auto id = scene.spawnPrimitive(
            assets,
            name,
            "Cube",
            pv.materialName,
            pv.position,
            pv.scale,
            ecs::BodyType::Static,
            400.0f,
            ecs::ColliderShape::Box);

        auto& reg = scene.registry();
        if (auto* tr = reg.tryGet<ecs::TransformComponent>(id))
        {
            tr->rotation = pv.rotation;
        }
        if (auto* mr = reg.tryGet<ecs::MeshRendererComponent>(id))
        {
            mr->colorTint = Vec4(pv.tintColor, 1.0f);
        }
        if (auto* tag = reg.tryGet<ecs::TagComponent>(id))
        {
            tag->tag = "PlayerBuilt";
        }

        reg.emplace<ecs::DestructibleComponent>(id, ecs::DestructibleComponent{
            .hp = 120.0f,
            .maxHp = 120.0f,
            .shattered = false,
            .harvestResource = pv.resourceName,
            .harvestYield = 1,
            .debrisCount = 5,
            .debrisColor = pv.tintColor
        });
        reg.emplace<ecs::NetworkIdentityComponent>(id, ecs::NetworkIdentityComponent{
            .netId = 5000u + id.index,
            .isLocalOwned = true,
            .replicateTransform = true,
            .replicateVitals = false
        });
        reg.emplace<ecs::WorldStreamCellComponent>(id, ecs::WorldStreamCellComponent{});

        EmberVFXSystem::triggerWorldBurst(scene, pv.position, EmberPreset::ArcaneSparks, 18);
        if (audio) audio->playEffect3D(SoundEffect::LeverPull, pv.position, 0.72f, 28.0f, 1.15f);
        scene.updateWorldTransforms();
        return id;
    }
}
