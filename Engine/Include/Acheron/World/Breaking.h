#pragma once
// Things that break (T25.9): a mesh cut into pieces in advance, and what holds them together while it is played.
// Docs/Gameplay/Phase25.md, section T25.9.
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/Scene.h>
#include <future>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace acheron::world
{
    // ---- cutting ----------------------------------------------------------------------------------------
    struct FractureSettings
    {
        BreakPattern pattern{ BreakPattern::Chunks };
        u32 pieces{ 24 };              // about as many; parts that do not hang together are pieces of their own
        u32 seed{ 1 };
        f32 rough{ 0.3f };             // of the new faces, 0 = flat
        f32 tile{ 1.0f };              // m that the texture covers on them
        Vec3 scale{ 1, 1, 1 };         // the pieces have the size of the world
        bool apart{ false };           // the new faces as meshes of their own, for another material
    };
    struct FracturePiece
    {
        content::MeshData skin, inside;  // around `middle`; inside: empty unless `apart`
        Vec3 middle{};                   // in the space of the mesh, times `scale`
        AABB bounds{};                   // there, too
        bool deep{ false };              // all of its faces are new ones
        f32 volume{ 0.0f };              // cubic metres
    };
    struct FractureBond { u32 a{ 0 }, b{ 0 }; f32 area{ 0.0f }; Vec3 at{}; };  // two pieces that touch
    struct Fracture
    {
        std::vector<FracturePiece> pieces;
        std::vector<FractureBond> bonds;
        AABB bounds{};
        f32 volume{ 0.0f }, size{ 0.0f };  // of all; the usual width of a piece
        std::vector<std::pair<Vec3, Vec3>> lines;  // where the cuts come to the surface, for the editor
        f64 milliseconds{ 0.0 };
    };
    // Any thread. The mesh should be closed; one with holes gives pieces with holes. Empty: nothing to cut.
    [[nodiscard]] Fracture fracture(std::span<const content::Vertex> vertices, std::span<const u32> indices, const FractureSettings& how);

    // ---- breaking ---------------------------------------------------------------------------------------
    // Damages what can break around a point; `push` in m/s for what comes off there, `burst` in Ns away from the point. radius 0: as far
    // as the damage reaches. `only`: this thing or one it is a part of. How many things were hit.
    struct BreakBlow { DVec3 at{}; f32 damage{ 0.0f }, radius{ 0.0f }; Vec3 push{}; f32 burst{ 0.0f }; };
    u32 breakAt(Scene& scene, const BreakBlow& blow, EntityId only = ecs::kNullEntity);
    [[nodiscard]] EntityId breakableOf(const Scene& scene, EntityId e);  // the thing with the Breakable that `e` is or was a part of
    [[nodiscard]] f32 brokenShare(const Scene& scene, EntityId breakable);  // 0 .. 1 of its pieces came off

    struct BreakEvent
    {
        EntityId thing{ ecs::kNullEntity };
        DVec3 at{};
        u32 pieces{ 0 };     // came off just now
        bool whole{ false }; // nothing is left of it: destroy it
        u64 sound{ 0 }, effect{ 0 };
    };

    class Breakables
    {
    public:
        ~Breakables();
        // Once a frame between the physics and the transforms. `wait`: until everything is cut, for pictures that must be the same.
        void update(Scene& scene, content::AssetDatabase& assets, JobSystem& jobs, std::span<const physics::CollisionEvent> hits, f32 dt, bool playing, bool wait);
        [[nodiscard]] const std::vector<BreakEvent>& events() const noexcept { return m_events; }  // of the last update
        // For the editor: cut it now; null until that is done.
        [[nodiscard]] std::shared_ptr<const Fracture> preview(const Scene& scene, content::AssetDatabase& assets, JobSystem& jobs, EntityId e);
        void reset();  // another scene

        struct Stats { u32 things{ 0 }, ready{ 0 }, broken{ 0 }, loose{ 0 }, pieces{ 0 }; f32 milliseconds{ 0 }, most{ 0 }, cutMs{ 0 }; };
        [[nodiscard]] const Stats& stats() const noexcept { return m_stats; }
        u32 mostLoose{ 600 };  // more than these: the oldest go first

    private:
        struct Set  // one way to cut one mesh, for all things that share it
        {
            u64 key{ 0 };
            std::future<std::shared_ptr<Fracture>> cutting;
            std::shared_ptr<const Fracture> cut;   // without its meshes once they are handed over
            std::shared_ptr<Fracture> toHand;
            std::vector<u64> skin, inside;
            bool ready{ false };
            u64 seen{ 0 };
        };
        struct Body { EntityId entity{ ecs::kNullEntity }; Vec3 origin{}; };  // of a group; origin: in the space of the cut
        struct Thing
        {
            u32 known{ 0 };
            EntityId root{ ecs::kNullEntity };
            std::shared_ptr<Set> set;
            std::vector<f32> health;               // of the bonds
            std::vector<EntityId> pieces;
            std::vector<i32> groups;               // as they are here
            std::unordered_map<i32, Body> bodies;
            Vec3 scale{ 1, 1, 1 };
            bool still{ true }, begun{ false }, over{ false };
            f32 gone{ 0.0f }, again{ 0.0f };       // since nothing is left; until the weight is looked at again
            f32 mass{ 0.0f };                      // of the whole; 0 = by its material
            u64 seen{ 0 };
        };
        struct Loose { EntityId body; f32 age{ 0 }, stays{ 0 }, fade{ 0 }; Vec3 scale{ 1, 1, 1 }; u32 pieces{ 1 }; };

        [[nodiscard]] std::shared_ptr<Set> setOf(const Scene& scene, content::AssetDatabase& assets, JobSystem& jobs, EntityId e, const BreakableComponent& b);
        void handOver(content::AssetDatabase& assets, Set& set, f64 budgetMs);
        void open(Scene& scene, Thing& t, const std::vector<i32>& gone);
        struct Reached { BreakBlow blow; f32 radius{ 1.0f }; };
        u32 regroup(Scene& scene, Thing& t, std::vector<i32> now, std::span<const Reached> blows);  // how many came off
        [[nodiscard]] std::vector<i32> connected(const Thing& t, const BreakableComponent& b) const;
        [[nodiscard]] static bool holdsAt(const Fracture& cut, usize piece, BreakHold hold);
        bool weigh(Thing& t, const BreakableComponent& b) const;
        f32 strike(Scene& scene, Thing& t, const BreakableComponent& b, const BreakBlow& blow);  // how far it reached, 0: nothing gave way
        void placeOf(const Scene& scene, const Thing& t, i32 group, DVec3& position, Quat& rotation, Vec3& origin) const;
        void age(Scene& scene, f32 dt);

        std::unordered_map<u64, std::shared_ptr<Set>> m_sets;
        std::unordered_map<u64, Thing> m_things;  // by EntityId
        std::vector<Loose> m_loose;
        std::vector<BreakEvent> m_events;
        static std::vector<u64> s_free;           // meshes of sets that nobody needs; of all, as they have the same assets. Main thread
        static u32 s_made;
        u32 m_known{ 0 };
        u64 m_frame{ 0 };
        const Scene* m_scene{ nullptr };
        Stats m_stats;
    };

    [[nodiscard]] std::string checkBreaking(JobSystem& jobs);  // self-test of cutting; empty = fine
    [[nodiscard]] std::string checkBreaking(content::AssetDatabase& assets, JobSystem& jobs);  // and of breaking
}
