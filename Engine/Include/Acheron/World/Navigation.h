#pragma once
// =====================================================================================
// T24.1 Navigation: walkable ground as polygons in tiles, built in the background from
// terrain, colliders and trees; paths over it (A*, then pulled tight); agents that walk
// them and keep out of each other's way; jumps, ladders and doors.
//
//   Ground that stands still is part of the mesh. A body that moves is not: agents walk
//   around it, and once it has come to rest its tile is built again with it.
//
// Places are DVec3; a tile keeps floats relative to its own corner. Tiles exist around the
// agents and along their way only. Nothing here costs anything without an agent.
// =====================================================================================

#include <Acheron/Core/JobSystem.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <functional>
#include <memory>
#include <vector>

namespace acheron::world
{
    class Scene;
    using ecs::EntityId;

    enum class NavAgentState : i32 { Idle = 0, Moving = 1, Arrived = 2, Failed = 3 };
    enum class NavLinkKind : i32 { Jump = 0, Ladder = 1, Door = 2 };

    // =================================================================================
    // Components
    // =================================================================================

    // An entity that finds its way. With a CharacterControllerComponent the physics walks it, without one it is moved along the mesh.
    struct NavAgentComponent
    {
        f32 speed{ 4.0f };               // m/s
        f32 radius{ 0.4f };              // m, for keeping out of each other's way (walls: NavSettings::agentRadius)
        f32 acceleration{ 12.0f };       // m/s^2
        f32 stopDistance{ 0.2f };        // m from the goal at which it has arrived
        DVec3 goal{};                    // where it walks to while it is Moving
        NavAgentState state{ NavAgentState::Idle };
        bool avoidance{ true };          // keep out of the way of other agents and of moving bodies

        // Runtime, not saved.
        std::vector<DVec3> path{};
        std::vector<EntityId> pathLinks{};  // per point: the NavLink that leads to it (null = on foot); empty = none at all
        u32 pathIndex{ 0 };
        f32 pathLeft{ 0.0f };            // m to the end of the path
        f32 pathRest{ 0.0f };            // m from path[pathIndex] to the end
        std::vector<u32> pathTiles{};    // sorted: a change in one of them asks for the way again
        bool pathReady{ false };
        bool pathPartial{ false };       // the path ends short of the goal, as near as it got
        DVec3 velocity{};
        DVec3 askedGoal{};               // the goal the newest request is for
        u32 requestSerial{ 0 }, pathSerial{ 0 };  // equal: no request is waiting
        u64 poly{ 0 };                   // the polygon it stands on
        u32 retries{ 0 };                // paths in a row that got no nearer
        f32 nearestYet{ 0.0f };          // m to the goal at the last retry
        f32 wait{ 0.0f };                // s before the next request
        f32 lost{ 0.0f };                // s without ground under it
        f32 stuck{ 0.0f };               // s it wants to walk and does not get on
        EntityId link{};                 // the NavLink it is on
        DVec3 linkFrom{}, linkTo{};
        f32 linkTime{ 0.0f }, linkSeconds{ 0.0f }, linkWait{ 0.0f };
    };

    // T26.6: with this a NavAgent flies or swims instead of walking. Without a CharacterController and without gravity.
    enum class FlyerMedium : i32 { Air = 0, Water = 1 };
    struct FlyerComponent
    {
        FlyerMedium medium{ FlyerMedium::Air };
        f32 turn{ 140.0f };              // degrees per second
        f32 tilt{ 35.0f };               // degrees: how far it leans into curves and points up and down

        // Runtime, not saved.
        bool landing{ false }, landed{ false }, asking{ false }, reachable{ false }, posed{ false };
        DVec3 touch{};                   // where it sits down
        DVec3 from{}, to{};              // the free places the search is between
        u32 retries{ 0 };
        f32 heading{ 0 }, pitch{ 0 }, roll{ 0 };  // radians
    };

    // A jump, ladder or door between two places (local to the entity).
    struct NavLinkComponent
    {
        NavLinkKind kind{ NavLinkKind::Jump };
        Vec3 start{ 0, 0, 0 };
        Vec3 end{ 0, 0, 2 };
        f32 cost{ 2.0f };                // s: how much it is worth to walk around it
        f32 wait{ 0.0f };                // s an agent stands in front of it first (a door that opens)
        bool bidirectional{ true };
    };

    // A box in which walking costs more, or is not allowed.
    struct NavAreaComponent
    {
        Vec3 halfExtents{ 2, 2, 2 };
        f32 cost{ 3.0f };                // times as long as on open ground, at least 1
        bool blocked{ false };
    };

    // =================================================================================
    // Settings and statistics
    // =================================================================================

    struct NavSettings
    {
        f32 cellSize{ 0.2f };            // m, one column of a tile
        f32 tileSize{ 32.0f };           // m, one tile side
        f32 agentRadius{ 0.4f };         // m the middle of an agent stays away from walls and drops
        f32 agentHeight{ 1.8f };         // m
        f32 agentMaxClimb{ 0.45f };      // m, step height
        f32 agentMaxSlope{ 48.0f };      // degrees
        f32 streamRadius{ 64.0f };       // m around every agent and along the line to its goal that have tiles
        u32 maxTiles{ 4096 };            // the ones not needed for longest are thrown out beyond this
        u32 maxBuildsInFlight{ 8 };      // background jobs at once
        u32 startsPerFrame{ 4 };         // tiles handed to the jobs per frame (gathering is on the main thread)
        u32 installsPerFrame{ 4 };       // finished tiles taken per frame
        u32 pathNodesPerFrame{ 1500 };   // polygons all searches of a frame look at; counted, not timed: the same every run
        u32 airNodesPerFrame{ 2500 };    // T26.6: cubes all searches of a frame through air and water look at
        bool avoidance{ true };
    };

    struct NavEdge  // T26.5: where the walkable ground ends, at a wall or a drop
    {
        DVec3 at{};                      // on the ground
        Vec3 out{};                      // over the edge
    };

    struct NavStats
    {
        u32 tiles{ 0 }, tilesBuilding{ 0 }, tilesWaiting{ 0 }, tilesBuiltTotal{ 0 };
        u32 polys{ 0 }, links{ 0 }, agents{ 0 }, agentsMoving{ 0 };
        u32 paths{ 0 }, pathPartialTotal{ 0 }, pathFailedTotal{ 0 }, pathRepairedTotal{ 0 };
        f64 lastUpdateMs{ 0.0 }, lastStreamMs{ 0.0 }, lastPathMs{ 0.0 }, lastAgentMs{ 0.0 };
        f64 tileBuildMsAvg{ 0.0 }, tileBuildMsMax{ 0.0 };
        u32 flyers{ 0 }, flying{ 0 }, airTiles{ 0 }, airBuiltTotal{ 0 };                       // T26.6
        f64 lastAirMs{ 0.0 }, lastAirStreamMs{ 0.0 }, lastAirPathMs{ 0.0 }, airBuildMsAvg{ 0.0 };
    };

    // =================================================================================
    // The system
    // =================================================================================

    class Navigation final : NonCopyable
    {
    public:
        Navigation();
        ~Navigation();

        // Throws away every tile and search; waits for background builds first.
        void reset();

        void setJobs(JobSystem* jobs) noexcept { m_jobs = jobs; }  // null: tiles are built at once, on this thread
        [[nodiscard]] NavSettings& settings() noexcept { return m_settings; }
        [[nodiscard]] const NavSettings& settings() const noexcept { return m_settings; }
        [[nodiscard]] const NavStats& stats() const noexcept { return m_stats; }

        bool enabled{ true };           // --no-navigation: off = no cost at all

        // One frame. Transforms must be up to date.
        void update(Scene& scene, f32 dt);

        bool moveTo(Scene& scene, EntityId entity, const DVec3& goal);
        void stopMoving(Scene& scene, EntityId entity);
        // T26.6: a flyer flies there and sits down. It takes off with the next moveTo().
        bool landAt(Scene& scene, EntityId entity, const DVec3& ground);
        [[nodiscard]] bool airFree(const DVec3& at, f32 radius, bool water) const;  // known, and room for this radius
        // The place nearest to `where` that can be reached from `from`, worked out at once. False: `from` is not on the mesh.
        bool nearestReachable(const DVec3& from, const DVec3& where, DVec3& out);
        // A path worked out at once (tools and tests). False: `start` is not on the mesh.
        bool findPathNow(const DVec3& start, const DVec3& goal, std::vector<DVec3>& out, bool& partial);

        // T26.5: the walkable ground nearest to a place, `aside` metres away at most. And its edges around one, every `step` metres.
        bool onGround(const DVec3& where, f32 aside, f32 up, f32 down, DVec3& out) const;
        void edges(const DVec3& center, f32 radius, f32 step, std::vector<NavEdge>& out) const;

        // The ground here changed in a way the colliders do not show: these tiles are built again.
        void invalidateTiles(const DVec3& center, f32 radius);

        // Waits for the background builds (shutdown and tests, never a frame).
        void flush();

        struct Event
        {
            enum class Kind : u8 { Arrived, Failed, Link } kind{ Kind::Arrived };
            EntityId agent{};
            EntityId link{};  // Link: the NavLink it stands in front of now
        };
        [[nodiscard]] const std::vector<Event>& events() const noexcept { return m_events; }
        void clearEvents() noexcept { m_events.clear(); }

        // Viewport display: polygons, ways between them, links, tiles being built and the path of `selected`.
        struct DebugLine { Vec3 a, b; u32 color; };  // RGBA8, world space
        void debugLines(std::vector<DebugLine>& out, const Scene& scene, EntityId selected, const DVec3& viewCenter) const;

        // Self-test: calls report(ok, what) for each part.
        static void check(JobSystem& jobs, const std::function<void(bool, const char*)>& report);

        struct Impl;
        [[nodiscard]] Impl* impl() noexcept { return m_impl.get(); }  // tests

    private:
        std::unique_ptr<Impl> m_impl;
        NavSettings m_settings{};
        NavStats m_stats{};
        JobSystem* m_jobs{ nullptr };
        std::vector<Event> m_events;
    };

    // The Navigation that last updated this scene (for script functions); null = none.
    Navigation* activeNavigation(const Scene& scene);
} // namespace acheron::world
