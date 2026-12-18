#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Assets/AssetManager.h>
#include <string>

namespace acheron
{
    // GPU-driven procedural terrain scatter rule (rocks, pebbles, shrubs, ruin debris).
    // Evaluated per-frame on compute shader around the camera using the synced 2D terrain heightfield,
    // surface slope, altitude, water level, and frustum culling without CPU entity explosion.
    struct WorldScatterRule
    {
        std::string name{ "ScatterRule" };
        MeshHandle mesh{};
        MaterialHandle material{};
        f32 cellSpacing{ 4.5f };
        f32 jitter{ 0.75f };
        f32 minScale{ 0.70f };
        f32 maxScale{ 1.35f };
        f32 minSlopeDeg{ 0.0f };
        f32 maxSlopeDeg{ 38.0f };
        f32 minAltitude{ -50.0f };
        f32 maxAltitude{ 250.0f };
        f32 waterClearance{ 0.35f };
        f32 maxDistance{ 85.0f };
        f32 alignToNormal{ 0.65f };
        u32 seed{ 1337u };
        bool enabled{ true };
    };
}
