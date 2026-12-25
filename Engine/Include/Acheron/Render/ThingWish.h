#pragma once
// T26.9: what a menu wants to see turned (Render/LivePictures.h draws it).
#include <Acheron/Core/Types.h>
#include <string>

namespace acheron::render
{
    struct ThingWish
    {
        std::string path;           // "live://thing/...": the texture it is painted into
        std::string what;           // a class, a mesh, or "entity:Name" / "entity:player" of the running game
        std::string material;       // for a mesh; empty = the plain one
        u32 width{ 256 }, height{ 256 };
        f32 turn{ 0.0f }, tilt{ 10.0f };  // degrees: about its own axis, and how far from above it is seen
        f32 zoom{ 1.0f };
        f32 light{ 1.0f };
        bool operator==(const ThingWish&) const = default;
    };
}
