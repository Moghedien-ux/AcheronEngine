#pragma once
// =====================================================================================
// T24.2 What characters notice, what they decide and how a group shares a fight.
//
//   Senses   sight, hearing and memory. Messages: noticed, lostSight, forgot, heardNoise.
//   Plans    a small text file (.achplan) says what to do in which case; its tasks are functions of the entity's script or
//            graph. A hierarchical task network: it is thought through ahead, with the effects of each task (after
//            Humphreys, "Exploring HTN Planners through Example", Game AI Pro, 2013).
//   Groups   minds with the same group tell each other what they see, spread around their enemy and take turns to attack.
//
// Nothing here runs without a Senses or Mind component. Format and use: Docs/Gameplay/Phase24.md, section T24.2.
// =====================================================================================

#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Mind/Places.h>
#include <Acheron/Reflect/Reflect.h>
#include <Acheron/Script/ScriptValue.h>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }
namespace acheron::entity { class EntityRuntime; }
namespace acheron::script { class Expression; }

namespace acheron::world
{
    // What one entity knows about another.
    struct Perceived
    {
        ecs::EntityId who{ ecs::kNullEntity };
        DVec3 place{};            // where it was last seen or heard
        Vec3 velocity{};          // when it was last seen
        f32 awareness{ 0.0f };    // 1 = noticed
        bool noticed{ false };
        bool visible{ false };    // right now, with its own eyes
        bool lost{ false };       // lostSight was sent
        f64 since{ 0.0 };         // the last time it saw it, heard it or was told where it is
        f64 noticedAt{ 0.0 };
    };

    // Eyes and ears.
    struct SensesComponent
    {
        bool enabled{ true };
        f32 sight{ 18.0f };          // m
        f32 sightAngle{ 130.0f };    // degrees, the whole cone
        f32 closeSight{ 2.0f };      // m: notices everything this near, also behind it
        f32 noticeSeconds{ 0.6f };   // to be sure of somebody halfway; faster near, slower far away
        f32 hearing{ 1.0f };         // times; 0 = deaf
        f32 memory{ 10.0f };         // s until it forgets somebody it no longer sees
        Vec3 eyes{ 0.0f, 1.55f, 0.0f };
        std::string team{};          // empty: its Noticeable's, or "player" for the character of the player
        std::string enemies{ "player" };  // teams it looks for, with ; between them

        // Runtime, not saved.
        std::vector<Perceived> known{};
        ecs::EntityId enemy{};       // the one it minds most
        DVec3 noise{};               // the last noise it has not looked after
        f64 noiseTime{ -1.0 };       // < 0: none
        f64 lastLook{ -1.0 }, nextLook{ -1.0 };
        u32 turn{ 0 };               // head and chest, by turns
    };

    // How well something can be seen and heard. Characters can be noticed without it.
    struct NoticeableComponent
    {
        std::string team{};
        f32 visibility{ 1.0f };      // times: 0 = cannot be seen, 0.3 = in high grass
        f32 steps{ 1.0f };           // times: how loud it walks
        f32 height{ 1.5f };          // m: where its head is
    };

    // Decides what its entity does.
    struct MindComponent
    {
        bool enabled{ true };
        reflect::AssetRef plan{};    // .achplan
        std::string group{};         // those with the same one act together
        i32 attackers{ 1 };          // of a group at once, on one enemy
        f32 attackPause{ 0.5f };     // s between two turns
        f32 tellDistance{ 40.0f };   // m: how far it hears its group
        f32 thinkInterval{ 0.15f };  // s
    };
}

namespace acheron::world { class Scene; }

namespace acheron::mind
{
    using ecs::EntityId;

    // =================================================================================
    // Plans
    // =================================================================================

    struct PlanExpr { std::shared_ptr<script::Expression> code; std::vector<u32> inputs; std::string text; };  // an expression and where its names are in Plan::names

    struct PlanTask
    {
        struct Method { PlanExpr when; bool always{ false }; std::vector<u32> steps; u32 line{ 0 }; };  // the first that fits
        struct Effect { u32 name{ 0 }; PlanExpr value; };
        std::string name;
        u32 line{ 0 };
        std::vector<Method> methods;     // not empty: made of other tasks
        std::string function;            // else: of the script or graph; "wait" and "nothing" are always there
        std::vector<PlanExpr> args;
        PlanExpr needs, holds, rests;    // no text: always, never, 0
        std::vector<Effect> sets;
        bool usesTurn{ false }, finishes{ false };
    };

    struct Plan
    {
        std::string path;
        std::vector<std::string> names;  // what conditions ask for; the first are kBuiltin
        std::vector<PlanTask> tasks;     // the first is where thinking starts
        bool usesTurns{ false };
    };
    inline constexpr std::string_view kPlanExtension = ".achplan";
    // Worked out for every mind before it thinks.
    inline constexpr std::string_view kBuiltin[] = { "enemy", "sees", "distance", "unseen", "noise", "turn", "group" };

    // Null with "Line n: ..." in `error`.
    [[nodiscard]] std::shared_ptr<const Plan> readPlan(std::string_view text, std::string& error);
    [[nodiscard]] std::string planTemplate(std::string_view name);  // what a new file starts with

    struct Thought  // what one look at a plan found
    {
        std::vector<u32> steps;      // tasks to run, in order
        std::vector<u32> way;        // which method of each compound task: smaller = more important
        std::string why;             // "live > fight"
        bool tooLong{ false };
        struct Line { u32 depth{ 0 }; std::string text; enum class Kind : u8 { Taken, No, NotReached } kind{ Kind::No }; };
        std::vector<Line> lines;     // only when asked for
    };
    // `state`: a value for each name of the plan. `ready`: may this task run now (its rest is over).
    void think(const Plan& plan, std::span<const script::Value> state, const std::function<bool(u32)>& ready, const std::function<bool(const PlanExpr&, std::span<const script::Value>, script::Value&)>& ask, Thought& out, bool explain);

    // =================================================================================
    // The system. EntityRuntime calls update() at the start of its frame.
    // =================================================================================

    struct MindSettings
    {
        bool enabled{ true };        // --no-ai
        u32 raysPerFrame{ 48 };      // of sight, counted so that every run is the same
        u32 thoughtsPerFrame{ 32 };
    };
    struct MindStats { u32 senses{ 0 }, minds{ 0 }, rays{ 0 }, thoughts{ 0 }, noises{ 0 }, late{ 0 }; f64 milliseconds{ 0.0 }, senseMs{ 0.0 }; };

    class MindSystem final : NonCopyable
    {
    public:
        MindSystem();
        ~MindSystem();
        void reset();
        void update(entity::EntityRuntime& runtime, world::Scene& scene, content::AssetDatabase& assets, f32 dt, std::span<const entity::Viewer> viewers = {});

        // ---- for scripts ----
        void noise(const DVec3& place, f32 metres, EntityId from);                  // heard this far on open ground, half as far through a wall
        void know(EntityId e, std::string_view name, const script::Value& value);   // for the conditions of its plan
        [[nodiscard]] script::Value known(EntityId e, std::string_view name) const;
        void alert(world::Scene& scene, EntityId e, EntityId enemy, f64 now);       // it knows of it at once
        void forget(world::Scene& scene, EntityId e, EntityId whom);                // null: everybody
        [[nodiscard]] bool canSee(const world::Scene& scene, EntityId e, EntityId target) const;  // nothing between them
        [[nodiscard]] static bool sameTeam(const world::Scene& scene, EntityId a, EntityId b);
        // Its place in a circle around its enemy, the group evenly spread and nobody crossing another's way.
        [[nodiscard]] DVec3 circleSpot(const world::Scene& scene, EntityId e, f32 metres) const;
        [[nodiscard]] std::vector<EntityId> group(const world::Scene& scene, EntityId e) const;   // with itself
        [[nodiscard]] std::string task(EntityId e) const;

        // ---- why ----
        struct Event { f64 time{ 0.0 }; std::string text; };
        struct Why
        {
            std::string plan, task, reason, error;
            std::vector<std::string> next;                              // tasks after this one
            std::vector<Thought::Line> lines;                           // the last look at the plan
            std::vector<std::pair<std::string, std::string>> values;
            std::vector<Event> history;                                 // newest last
            bool turn{ false };
        };
        void explain(EntityId e) noexcept { m_explained = e; }          // keep `lines` for this one
        [[nodiscard]] bool why(EntityId e, Why& out) const;
        struct DebugLine { DVec3 a, b; u32 color; };
        struct DebugText { DVec3 at; std::string text; u32 color; };
        void debug(const world::Scene& scene, EntityId selected, std::vector<DebugLine>& lines, std::vector<DebugText>& texts) const;

        MindSettings settings;
        PlaceSystem places;                                             // T26.5
        [[nodiscard]] const MindStats& stats() const noexcept { return m_stats; }

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        EntityId m_explained{ ecs::kNullEntity };
        MindStats m_stats{};
    };

    // Self-test: calls report(ok, what) for each part.
    void checkMinds(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& report);
}
