#pragma once

#include <Acheron/Assets/Mesh.h>
#include <memory>

namespace acheron
{
    class PrimitiveFactory final
    {
    public:
        static std::unique_ptr<Mesh> createCube(f32 size = 1.0f);
        static std::unique_ptr<Mesh> createSphere(f32 radius = 0.5f, u32 slices = 36, u32 stacks = 20);
        static std::unique_ptr<Mesh> createCylinder(f32 radius = 0.5f, f32 height = 1.5f, u32 slices = 32);
        static std::unique_ptr<Mesh> createCapsule(f32 radius = 0.5f, f32 cylinderHeight = 1.0f, u32 slices = 28, u32 stacks = 10);
        static std::unique_ptr<Mesh> createCone(f32 radius = 0.5f, f32 height = 1.5f, u32 slices = 32);
        static std::unique_ptr<Mesh> createTorus(f32 majorRadius = 0.65f, f32 minorRadius = 0.22f, u32 segments = 36, u32 tubeSegments = 20);
        static std::unique_ptr<Mesh> createPlane(f32 width = 10.0f, f32 depth = 10.0f, u32 subDivX = 1, u32 subDivZ = 1);
        static std::unique_ptr<Mesh> createTerrain(f32 width = 80.0f, f32 depth = 80.0f, u32 resolution = 96, f32 maxHeight = 7.5f, u32 seed = 1337);
    };
}
