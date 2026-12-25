#pragma once
// T24.1: the parts of Navigation (internal; NavigationCheck.cpp looks inside too).

#include "NavAir.h"
#include "NavAvoid.h"
#include "NavMesh.h"
#include <Acheron/World/Components.h>
#include <Acheron/World/Navigation.h>
#include <Acheron/World/Scene.h>
#include <atomic>
#include <deque>
#include <mutex>
#include <unordered_map>

namespace acheron::world
{
    namespace nav
    {
        // ---- a way through the polygons --------------------------------------------------
        struct OffLink { PolyRef to{ 0 }; DVec3 a{}, b{}; f32 cost{ 0 }; EntityId entity{}; };
        using OffLinks = std::unordered_map<PolyRef, std::vector<OffLink>>;

        // One search, in two parts. First A* over whole polygons: is there a way, and about how long is it? Where a polygon is entered
        // is a guess, so it can take the wrong side of a building. Then the shortest way of all that are shorter, if there is one:
        // over the parts of portals that a corner sees (Cui, Harabor, Grastien: "Compromise-free Pathfinding on a Navigation Mesh",
        // 2017). That part knows only open ground: ways over links and costly areas stay as the first part found them.
        // Its memory is kept from search to search.
        class PathSearch
        {
        public:
            void begin(const NavMesh& mesh, PolyRef from, const DVec3& start, PolyRef to, const DVec3& goal, u32 maxNodes);
            // Looks at up to `budget` polygons (counted down). True = finished.
            bool step(const NavMesh& mesh, const OffLinks& offLinks, u32& budget);
            [[nodiscard]] bool reached() const noexcept { return m_goalRef != 0 && !m_nodes.empty() && m_nodes[m_best].ref == m_goalRef; }
            // The path without its start, pulled tight. links: see NavAgentComponent::pathLinks.
            void result(const NavMesh& mesh, std::vector<DVec3>& points, std::vector<EntityId>& links, std::vector<u32>& tiles);

            [[nodiscard]] f32 firstLength() const noexcept { return m_firstLength; }

        private:
            struct Sight  // from a corner (root) through a part of a portal into a polygon
            {
                PolyRef ref{ 0 };
                u32 parent{ 0xffffffffu };
                Vec3 root{}, left{}, right{};
                f32 g{ 0 }, f{ 0 };       // to the root; at least, to the goal
                u8 corners{ 0 };
                u8 from{ 4 };             // the side of the polygon it came in by
            };
            void beginSights(const NavMesh& mesh);
            bool stepSights(const NavMesh& mesh, u32& budget);
            void look(u32 parent, PolyRef to, u8 side, const Vec3& root, f32 g, const Vec3& left, const Vec3& right, u8 corners);
            [[nodiscard]] bool rootIsBest(const Vec3& root, f32 g);
            void pullTight(const NavMesh& mesh);

            struct Node
            {
                PolyRef ref{ 0 };
                u32 parent{ 0xffffffffu };
                f32 g{ 0 }, f{ 0 };
                Vec3 entry{};             // where this polygon was entered, relative to the start
                Vec3 left{}, right{};     // the way in; of an off-mesh link its two ends
                EntityId link{};
                bool closed{ false };
            };
            u32 nodeOf(PolyRef ref);      // finds or makes it
            void reachNode(u32 from, PolyRef to, f32 g, const Vec3& entry, const Vec3& left, const Vec3& right, EntityId link);

            std::vector<Node> m_nodes;
            std::vector<u32> m_table;     // open addressing, node index + 1
            std::vector<u32> m_heap;
            std::vector<Sight> m_sights;
            std::unordered_map<u64, f32> m_roots;   // the shortest way to a corner so far
            bool m_second{ false }, m_shorter{ false };
            u32 m_found{ 0 };             // the sight that has the goal
            f32 m_firstLength{ 0 };
            std::vector<DVec3> m_points;  // the first path
            std::vector<EntityId> m_links;
            DVec3 m_origin{};
            Vec3 m_goal{};
            PolyRef m_goalRef{ 0 };
            u32 m_best{ 0 }, m_looked{ 0 }, m_maxNodes{ 0 };
            f32 m_bestLeft{ 0 };
            // scratch of result()
            std::vector<u32> m_chain;
            std::vector<std::pair<Vec3, Vec3>> m_portals;
            std::vector<Vec3> m_pulled;
        };

        // Shared with the jobs, so a late tile never meets a Navigation that is gone.
        struct Finished
        {
            std::mutex mutex;
            std::vector<Tile> tiles;
            std::vector<AirTile> air;
            std::atomic<u32> inFlight{ 0 };
        };
    }

    struct Navigation::Impl
    {
        explicit Impl(Navigation& o) : owner(o), mesh(o.m_settings), finished(std::make_shared<nav::Finished>()) {}

        Navigation& owner;
        nav::NavMesh mesh;
        nav::OffLinks offLinks;
        nav::PathSearch search, atOnce;
        std::mutex atOnceMutex;
        std::shared_ptr<nav::Finished> finished;
        u32 frame{ 0 };

        void update(Scene& scene, JobSystem* jobs, f32 dt);

        // ---- which tiles exist -------------------------------------------------------
        struct Slot
        {
            u64 hash{ 0 };          // of what the installed tile was made from
            u32 serial{ 0 };        // of the newest build
            u32 lastNeeded{ 0 }, lastStart{ 0 };
            u32 edits{ 0 };         // of the large terrain under it
            bool ready{ false }, building{ false }, waiting{ false };
        };
        std::unordered_map<u32, Slot> slots;
        std::deque<u32> waitingNear, waitingFar;
        std::vector<nav::Tile> arrived;     // finished, not installed yet
        std::vector<u32> changed;           // installed this frame
        u32 building{ 0 }, serial{ 0 };
        usize agentCursor{ 0 }, reviewCursor{ 0 };
        std::vector<u32> review;            // keys, looked at one per frame

        void want(u32 key, bool near_);
        void again(u32 key);                // this tile's surroundings changed
        void againRange(const DVec3& lo, const DVec3& hi);
        void needTiles(Scene& scene);
        void startBuilds(JobSystem* jobs);
        void takeTiles();
        void dropTiles();
        [[nodiscard]] std::shared_ptr<nav::TileInput> gather(u32 key, Slot& slot, u32 airLayer = 0xffffffffu) const;

        // ---- what stands in the world --------------------------------------------------
        struct Shape { u32 kind{ 0 }; DVec3 center{}; Quat rotation{}; Vec3 half{}; f32 radius{ 0 }, height{ 0 };
                       std::shared_ptr<const physics::ConvexHull> hull; std::shared_ptr<const physics::CollisionMesh> mesh; DVec3 origin{}; Vec3 scale{ 1, 1, 1 }; u64 made{ 0 }; };  // T25.1: with these `center` and `half` are the box around it
        struct Solid { EntityId e{}; Shape shape; i32 tx0{ 0 }, tx1{ -1 }, tz0{ 0 }, tz1{ -1 }; Mat4 world{}; u64 colliderHash{ 0 }; u32 seen{ 0 }; };
        struct Body
        {
            EntityId e{};
            Shape shape;
            DVec3 restCenter{};
            Quat restRotation{};
            Mat4 world{};
            Vec3 velocity{};
            u32 still{ 0 };     // frames
            bool inMesh{ false }, small_{ false };
        };
        struct Area { EntityId e{}; nav::NavArea box; DVec3 center{}; };
        std::unordered_map<EntityId, Solid> solids;
        std::unordered_map<u32, std::vector<EntityId>> solidsOf;  // by tile
        std::unordered_map<EntityId, Body> bodies;
        std::vector<Area> areas;
        u64 areasHash{ 0 }, linksHash{ 0 };
        bool linksStale{ true };
        usize colliderCursor{ 0 }, colliderCount{ 0 };
        EntityId firstCollider{ ecs::kNullEntity };
        u32 round{ 0 };

        const TerrainComponent* terrain{ nullptr };
        DVec3 terrainPlace{};
        const LargeTerrainComponent* largeTerrain{ nullptr };
        DVec3 largeCorner{};
        u64 largeCursor{ 0 };
        std::shared_ptr<content::TerrainStore> largeStore;
        std::unordered_map<u32, u32> largeEdits;    // nav tile -> count

        [[nodiscard]] static Shape shapeOf(const Scene& scene, EntityId e, const ColliderComponent& c, const TransformComponent& t);
        void putSolid(EntityId e, const Shape& s, const Mat4& world, u64 colliderHash);
        void dropSolid(EntityId e);
        void lookAtCollider(Scene& scene, EntityId e);
        void lookAtColliders(Scene& scene);
        void lookAtBodies(Scene& scene, f32 dt);
        void lookAtTerrain(Scene& scene);
        void lookAtAreas(Scene& scene);
        void lookAtLinks(Scene& scene);

        // ---- paths ---------------------------------------------------------------------
        std::deque<EntityId> asking;
        EntityId searching{ ecs::kNullEntity };
        u32 searchSerial{ 0 }, searchRestarts{ 0 };
        void ask(NavAgentComponent& a);
        void runSearches(Scene& scene);
        void giveUp(EntityId e, NavAgentComponent& a);

        // ---- agents ----------------------------------------------------------------------
        struct Walker
        {
            EntityId e{};
            NavAgentComponent* a{ nullptr };
            TransformComponent* t{ nullptr };
            CharacterControllerComponent* cc{ nullptr };
            DVec3 pos{}, next{};
            Vec3 velocity{};
            f32 radius{ 0.4f };
            bool root{ true }, steers{ false };
            Vec3 wish{}, choice{};
        };
        struct Obstacle { const Body* body{ nullptr }; DVec3 base{}; f32 radius{ 0 }, height{ 0 }; };  // no body: a tree
        std::vector<Walker> walkers;
        std::vector<Obstacle> obstacles;
        std::vector<u32> walkerHead, walkerNext;                // a hash grid over the agents
        std::vector<u32> obstacleHead;
        std::vector<std::pair<u32, u32>> obstacleCells;         // obstacle, next
        void walk(Scene& scene, JobSystem* jobs, f32 dt);
        void fillGrids(const Scene& scene);
        bool followPath(Walker& w, f32 dt);                     // false = stands still
        bool onLink(Scene& scene, Walker& w, f32 dt);
        [[nodiscard]] Vec3 wanted(const Walker& w) const;
        [[nodiscard]] Vec3 steer(u32 index, const Vec3& wish);
        void pushApart();
        template <class W> void place(Scene& scene, W& w, const DVec3& to) const
        {
            if (w.root) { w.t->position = to; return; }
            scene.setWorldTransform(w.e, w.t->world.withTranslation(to.toFloat()));
        }

        // ---- T26.6: air and water (NavAir.cpp) ---------------------------------------------
        struct Flyer
        {
            EntityId e{};
            FlyerComponent* f{ nullptr };
            NavAgentComponent* a{ nullptr };
            TransformComponent* t{ nullptr };
            DVec3 pos{};
            Vec3 v{}, wish{};
            u32 layer{ 0 };
            bool root{ true }, free{ false };
            Vec3 aside{};
        };
        nav::AirSpace air;
        nav::AirSearch airSearch;
        std::unordered_map<u64, Slot> airSlots;
        std::deque<u64> airWaiting;
        std::vector<nav::AirTile> airArrived;
        std::deque<EntityId> airAsking;
        EntityId airSearching{ ecs::kNullEntity };
        u32 airSearchLayer{ 0 }, airBuilding{ 0 };
        std::vector<Flyer> flyers;
        std::shared_ptr<const WaterField> water;
        void airWant(u32 layer, u32 tile);
        [[nodiscard]] bool airReady(u32 layer, u32 tile);
        void airAgain(u32 tile);
        void airTiles(JobSystem* jobs);
        [[nodiscard]] bool airCorridor(u32 layer, const DVec3& a, const DVec3& b);
        void airSearches(Scene& scene);
        void fly(Scene& scene, JobSystem* jobs, f32 dt);
        void flyAll(Scene& scene, f32 dt);
    };

    void checkAir(JobSystem& jobs, const std::function<void(bool, const char*)>& report);  // T26.6
} // namespace acheron::world
