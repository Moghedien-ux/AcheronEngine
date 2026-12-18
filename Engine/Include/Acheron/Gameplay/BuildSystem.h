#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <string>

namespace acheron
{
    class Scene;
    class AssetManager;
    class AudioEngine;
    class DebugRenderer;

    namespace ecs
    {
        struct InventoryComponent;
    }

    struct BuildPreview
    {
        Vec3 position{ 0.0f };
        Quat rotation{ Quat::identity() };
        Vec3 scale{ 3.2f, 3.0f, 0.28f };
        u8   pieceKind{ 0 }; // 0=Wall, 1=Floor, 2=Ramp, 3=Roof
        i32  resourceCost{ 2 };
        bool canAfford{ true };
        std::string resourceName{ "Wood" };
        std::string materialName{ "CarvedLimestone" };
        std::string pieceName{ "Timber Wall" };
        Vec3 tintColor{ 0.66f, 0.46f, 0.28f };
    };

    // Tactical 3D Grid Construction System (Wall / Floor / Ramp / Roof).
    // Snaps structures cleanly onto a 3.2m horizontal / 3.0m vertical grid, renders a live
    // glowing 3D hologram wireframe preview, consumes harvested materials, and spawns
    // solid, destructible, network-replicated structural cover pieces.
    class BuildSystem final
    {
    public:
        static constexpr f32 kGridSize    = 3.2f;
        static constexpr f32 kFloorHeight = 3.0f;

        [[nodiscard]] static BuildPreview computePreview(
            const Vec3& playerPos,
            const Vec3& lookDir,
            u8 pieceKind,
            f32 yawDeg,
            const Scene& scene,
            const ecs::InventoryComponent* inv);

        static void drawHologram(const BuildPreview& preview, DebugRenderer& debug);

        static ecs::EntityId placePiece(
            const BuildPreview& preview,
            Scene& scene,
            AssetManager& assets,
            ecs::InventoryComponent* inv,
            AudioEngine* audio = nullptr);

        [[nodiscard]] static const char* pieceLabel(u8 pieceKind) noexcept;
    };
}
