#pragma once

#include <Acheron/Assets/Mesh.h>
#include <memory>

namespace acheron
{
    // High-detail sculpted architectural, natural, foliage, water, and artifact mesh generators
    class WorldMeshFactory final
    {
    public:
        static std::unique_ptr<Mesh> createAncientColumn(f32 height = 6.2f, f32 radius = 0.56f);
        static std::unique_ptr<Mesh> createRuinedArch(f32 span = 5.4f, f32 height = 5.8f, f32 thickness = 0.85f);
        static std::unique_ptr<Mesh> createRunicObelisk(f32 height = 5.2f);
        static std::unique_ptr<Mesh> createOakTree(u32 seed = 42);
        static std::unique_ptr<Mesh> createPineTree(u32 seed = 99);
        static std::unique_ptr<Mesh> createSculptedBoulder(f32 radius = 1.35f, u32 seed = 777);
        static std::unique_ptr<Mesh> createBrazierStand();
        static std::unique_ptr<Mesh> createAetherCrystalCluster(u32 seed = 314);
        static std::unique_ptr<Mesh> createRelicArtifact();
        static std::unique_ptr<Mesh> createWaterSurface(f32 width = 120.0f, f32 depth = 120.0f, u32 resolution = 80);
        static std::unique_ptr<Mesh> createGrassTuft();
        static std::unique_ptr<Mesh> createBlossomTree(u32 seed = 108);
        static std::unique_ptr<Mesh> createFloweringShrub(u32 seed = 204);
        static std::unique_ptr<Mesh> createStoneLantern();
        static std::unique_ptr<Mesh> createTerracedCliff(f32 width = 10.0f, f32 height = 6.5f, f32 depth = 6.0f, u32 seed = 512);
        static std::unique_ptr<Mesh> createStoneStairs(u32 steps = 8, f32 width = 2.8f, f32 rise = 0.24f, f32 run = 0.44f);
    };
}
