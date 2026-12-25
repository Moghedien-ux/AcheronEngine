#pragma once
// What is sent of an entity (T25.8): every field of its components, with the time it last changed.
#include <Acheron/Net/Link.h>
#include <Acheron/Reflect/Reflect.h>
#include <Acheron/World/Scene.h>

namespace acheron::content { class AssetDatabase; }

namespace acheron::net
{
    // Components that are sent, the same list in every program of a version.
    [[nodiscard]] const std::vector<const reflect::TypeInfo*>& sharedTypes();
    [[nodiscard]] u64 typesHash();  // two programs with another list do not understand each other

    void writeValue(BitWriter& w, const reflect::FieldInfo& f, const void* value);
    void readValue(BitReader& r, const reflect::FieldInfo& f, void* value);

    // ---- where something is ----------------------------------------------------------------------------------------------
    struct Pose
    {
        DVec3 position{};
        Quat rotation{};
        Vec3 velocity{};
        f32 yaw{ 0.0f };
        u32 flags{ 0 };  // of a character
        enum : u32 { Grounded = 1, Swimming = 2, Seated = 4, Down = 8, Rooted = 16 };
        [[nodiscard]] bool same(const Pose& o) const noexcept;  // as far as it can be sent
    };
    [[nodiscard]] Pose poseOf(world::Scene& scene, ecs::EntityId e);
    void place(world::Scene& scene, ecs::EntityId e, const Pose& p);
    void writePose(BitWriter& w, const Pose& p, const DVec3& near_, bool moves);  // near_: known to both sides
    [[nodiscard]] Pose readPose(BitReader& r, const DVec3& near_, bool& moves);
    [[nodiscard]] Pose between(const Pose& a, const Pose& b, f32 t);

    // ---- what components know and do not have as fields: attributes, playing animations, sprites -------------------------
    inline constexpr u32 kExtras = 3;
    // False: it has none of this kind. `before`: what was written last, to leave out what only looks different.
    bool writeExtra(u32 kind, world::Scene& scene, ecs::EntityId e, f64 now, BitWriter& w);
    void readExtra(u32 kind, world::Scene& scene, content::AssetDatabase& assets, ecs::EntityId e, f64 now, BitReader& r);
    [[nodiscard]] bool sameExtra(u32 kind, const std::vector<u8>& a, const std::vector<u8>& b);

    // ---- how a character moves: all that its next step depends on --------------------------------------------------------
    struct Walk
    {
        DVec3 position{};
        Quat rotation{};
        Vec3 velocity{}, dash{};
        f32 yaw{ 0.0f }, faceYaw{ 0.0f }, dashSeconds{ 0.0f }, dashLeft{ 0.0f }, coyote{ 0.0f }, through{ 0.0f }, hold{ 0.0f }, down{ 0.0f };
        bool grounded{ false }, facing{ false }, rooted{ false }, seated{ false }, swimming{ false };
        u64 ground{ 0 };      // what it stands on, and where on it
        Vec3 groundOffset{};
    };
    [[nodiscard]] Walk walkOf(world::Scene& scene, ecs::EntityId e);
    void setWalk(world::Scene& scene, ecs::EntityId e, const Walk& w);
    void writeWalk(BitWriter& w, const Walk& s);
    [[nodiscard]] Walk readWalk(BitReader& r);
}
