#pragma once
// T24.1: which way to walk in a crowd (internal to Navigation).
//
// Optimal reciprocal collision avoidance (van den Berg, Guy, Lin, Manocha: "Reciprocal n-Body Collision Avoidance", 2011),
// written from the paper. Everything another body forbids is a half-plane of velocities; the answer is the velocity nearest
// to the wanted one inside all of them. When there is none (a dense crowd) it is the one that breaks the worst of them least.

#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron::world::nav
{
    struct HalfPlane { f32 nx{ 0 }, nz{ 0 }, b{ 0 }; };  // allowed: n . v >= b

    // What a body at `to` (relative) that moves with `otherVelocity` forbids. radius: both together. share: how much of the way
    // out this agent takes (1/2 when the other one does the same). seconds: how far ahead it looks.
    [[nodiscard]] bool avoid(const Vec3& to, const Vec3& velocity, const Vec3& otherVelocity, f32 radius, f32 seconds, f32 share, HalfPlane& out);

    // The first `hard` half-planes (walls) are kept in any case.
    [[nodiscard]] Vec3 chooseVelocity(const Vec3& wanted, f32 maxSpeed, const std::vector<HalfPlane>& planes, usize hard);
}
