#pragma once
// =====================================================================================
// T26.5 Places for those who think.
//
//   Best place    a question in words: "around self 14; hidden enemy; near enemy 8; apart 3". Points on the walkable ground are
//                 gathered, valued and tried in the order of their value until one holds (after "Tactical Position Selection",
//                 Jack, Game AI Pro, 2013: cheap wishes first, rays and paths only for the best).
//   Cover         found along the edges of the walkable ground: a wall within reach that is between the place and the enemy.
//   Place To Use  a bench, a bar, a tool: who takes it has it to itself.
//   Patrol        along the points of a spline. Formation: places around or behind somebody. Population: comes and goes around the viewer.
//
// Used by scripts, graphs and plans; Patrol and Formation also walk by themselves. Off with the minds (--no-ai).
// Format and use: Docs/Gameplay/Phase26.md, section T26.5.
// =====================================================================================

#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Reflect/Reflect.h>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }
namespace acheron::entity { class EntityRuntime; struct Viewer; }

namespace acheron::world
{
    class Scene;

    // Somewhere to sit, work or lean. Several seats: several of them, as children.
    struct UsePlaceComponent
    {
        bool enabled{ true };
        std::string kind{ "sit" };       // what one does here; those who look for a place ask for it
        Vec3 at{ 0, 0, 0 };              // m, where one stands, as seen from the entity
        f32 turn{ 0.0f };                // degrees, where one looks
        reflect::AssetRef clip{};        // played meanwhile
        f32 least{ 5.0f }, most{ 20.0f };  // s that one stays
        f32 fromHour{ 0.0f }, toHour{ 24.0f };

        ecs::EntityId user{ ecs::kNullEntity };  // Runtime
    };

    enum class PatrolOrder : i32 { Around = 0, BackAndForth = 1, Once = 2 };
    struct PatrolComponent
    {
        reflect::EntityRef path{};       // a spline, or anything with children: they are the points
        PatrolOrder order{ PatrolOrder::Around };
        f32 speed{ 1.4f };               // m/s
        f32 wait{ 0.0f };                // s at each point
        bool walks{ true };              // by itself. Off: only scripts ask for patrolPlace()

        // Runtime
        i32 next{ -1 }, step{ 1 };
        f32 left{ 0.0f };
        bool there{ true };
    };

    enum class FormationShape : i32 { Line = 0, Column = 1, Wedge = 2, Circle = 3 };
    struct FormationComponent
    {
        reflect::EntityRef leader{};
        FormationShape shape{ FormationShape::Wedge };
        f32 spacing{ 1.8f };             // m
        f32 hurry{ 1.7f };               // times the pace of the leader, to catch up
        bool walks{ true };              // by itself. Off: only scripts ask for formationPlace()

        // Runtime
        DVec3 goal{};
        f32 again{ 0.0f };
        bool going{ false };
    };

    // Somebody around the player: they appear out of sight and go again when nobody is near.
    struct PopulationComponent
    {
        bool enabled{ true };
        reflect::AssetRef what{};        // a class
        i32 count{ 6 };
        f32 radius{ 30.0f };             // m around the entity where they appear
        f32 comes{ 70.0f };              // m from a viewer to the rim of it
        f32 goes{ 95.0f };               // m from every viewer: one that is this far away is taken away
        f32 nearest{ 15.0f };            // m: never nearer, however well hidden
        std::string kind{};              // they begin at a place to use of this kind, as long as there are any
        f32 fromHour{ 0.0f }, toHour{ 24.0f };
        f32 pause{ 0.5f };               // s between two of them
        f32 again{ 30.0f };              // s until another one comes for one that died or was destroyed
        std::vector<std::string> members{};  // who is there, for saved games

        // Runtime
        f32 wait{ 0.0f };
        u32 tries{ 0 };
    };
}

namespace acheron::mind
{
    using ecs::EntityId;

    struct PlaceQuery
    {
        enum class Source : u8 { Around, Ring, Walls, Places };
        enum class Wish : u8 { Near, Far, Within, Beyond, Hidden, Seen, Cover, Low, Behind, Beside, Apart, Reachable };
        struct Rule { Wish wish{ Wish::Near }; std::string who; f32 metres{ 0.0f }, weight{ 1.0f }; };
        Source source{ Source::Around };
        std::string who{ "self" }, kind;
        f32 radius{ 10.0f };
        std::vector<Rule> rules;
    };
    // Null with what is wrong in `error`.
    [[nodiscard]] std::shared_ptr<const PlaceQuery> readPlaceQuery(std::string_view text, std::string& error);

    struct PlaceStats { u32 questions{ 0 }, points{ 0 }, rays{ 0 }, paths{ 0 }, users{ 0 }, walking{ 0 }, population{ 0 }; f64 milliseconds{ 0.0 }; };

    class PlaceSystem final : NonCopyable
    {
    public:
        PlaceSystem();
        ~PlaceSystem();
        void reset();
        // Patrols, formations, populations and places whose user is gone.
        void update(entity::EntityRuntime& runtime, world::Scene& scene, content::AssetDatabase& assets, std::span<const entity::Viewer> viewers, f32 dt);

        // `given`: what a, b and c mean in the question. False: there is none, or `error` says why.
        bool best(world::Scene& scene, EntityId asker, std::string_view question, std::span<const DVec3> given, f64 now, DVec3& out, std::string& error);

        // The nearest free place of a kind, taken for `who`. What it had before is given back.
        EntityId claim(world::Scene& scene, EntityId who, std::string_view kind, f32 metres);
        void leave(world::Scene& scene, EntityId who);
        [[nodiscard]] EntityId claimed(const world::Scene& scene, EntityId who) const;

        // The point a patrol goes to now; `on`: it was there, the next one.
        [[nodiscard]] bool patrolPlace(world::Scene& scene, EntityId who, bool on, DVec3& out);
        [[nodiscard]] bool formationPlace(world::Scene& scene, EntityId who, DVec3& out, f32& pace);

        struct Tried { DVec3 at; f32 value; enum class How : u8 { NotTried, No, Taken } how; };
        [[nodiscard]] std::span<const Tried> lastTried(EntityId who) const;  // of the last question of `watch`
        EntityId watch{ ecs::kNullEntity };
        [[nodiscard]] const PlaceStats& stats() const noexcept { return m_stats; }

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        PlaceStats m_stats{};
    };
    [[nodiscard]] f32 hourNow(const world::Scene& scene);  // of the Environment, 0 .. 24

    // Self-test: calls report(ok, what) for each part.
    void checkPlaces(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& report);
}
