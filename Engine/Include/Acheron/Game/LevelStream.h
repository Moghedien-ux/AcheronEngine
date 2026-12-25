#pragma once
// Pieces of a level that come and go while the game runs (T25.4): the cells of a large world and levels inside of levels.
// Docs/Gameplay/Phase25.md, section T25.4.
//   * Files are read and differences are worked out on other threads. Entities are made and taken away on the main thread, for a
//     few milliseconds in each frame, the nearest piece first. Logic of a piece starts when all of it is there.
//   * A piece that goes leaves the difference to how it was made, like a level that is left. What has moved into another cell
//     belongs to that one from then on.
//   * Where a source (player, camera, Streaming Source) stands, the piece is there at once, whatever it takes.
#include <Acheron/World/Levels.h>
#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace acheron::game
{
    struct GameSystems;

    struct StreamStats
    {
        u32 parts{ 0 }, here{ 0 }, reading{ 0 }, entities{ 0 }, pictures{ 0 };  // entities: topmost ones
        u32 arrived{ 0 }, left{ 0 }, atOnce{ 0 };                               // since the start; atOnce: the frame had to wait
        f64 ms{ 0.0 }, mostMs{ 0.0 };                                           // of the main thread; most: without those at once
    };

    class LevelStream : NonCopyable
    {
    public:
        using Reader = std::function<std::optional<JsonValue>(const std::string& path)>;
        explicit LevelStream(const GameSystems& systems);
        ~LevelStream();

        Reader readPiece;            // a level inside of this one, or a cell that is not in memory
        bool readOnWorkers{ false }; // readPiece may be called from any thread
        f64 budgetMs{ 2.0 };         // for each frame

        // The level: `cells` as cutLevel made them, or named by the document of a package. `states`: how pieces were left, by key.
        // `whole`: the scene still has what belongs to the cells. Everything near the viewers is there afterwards.
        // `base`: the document of the level itself.
        void begin(const std::string& level, const JsonValue& base, const std::vector<world::LevelCell>& cells, const JsonValue* states, bool whole, const DVec3* viewer);
        void started();  // the entities of the scene run now: logic that came with begin() gets what it knew
        void end();  // forgets everything; the scene stays as it is
        void update(const DVec3* viewer);
        [[nodiscard]] const StreamStats& stats() const noexcept { return m_stats; }
        void forgetMost() noexcept { m_stats.mostMs = 0.0; }
        [[nodiscard]] bool active() const noexcept { return !m_parts.empty(); }
        enum class CellState : u8 { None, Away, Moving, Here };
        [[nodiscard]] CellState cellState(i32 x, i32 z) const;
        [[nodiscard]] bool idle() const noexcept;  // nothing is on its way

        // For saving. collect() on the main thread, statesOf() anywhere: it also takes what belongs to the pieces out of `logic`
        // and `components`, which are those of the whole scene.
        struct Collected;
        [[nodiscard]] std::shared_ptr<Collected> collect();
        [[nodiscard]] static JsonValue statesOf(const Collected& c, JsonValue::Object& logic, JsonValue::Object& components);

    private:
        enum class Stage : u8 { Away, Reading, Arriving, Here, Leaving, Closing };
        struct Read
        {
            std::shared_ptr<const JsonValue> base;           // { "entities" } as it was made, in its place
            std::shared_ptr<const JsonValue> entities;       // the list as it is now
            std::shared_ptr<const JsonValue> components, logic;
            std::shared_ptr<const JsonValue> pictures;
            bool bounded{ false };
            DVec3 low{}, high{};
        };
        struct Source { DVec3 at; f32 radius; };
        struct Part
        {
            u64 key{ 0 };
            bool cell{ false };
            i32 x{ 0 }, z{ 0 };
            ecs::EntityId owner{ ecs::kNullEntity };  // of a level part
            std::vector<std::string> path;       // the levels around it and its own, to stop one that is inside of itself
            world::PartPlace place{};
            DVec3 low{}, high{};
            f32 distance{ 0.0f }, farDistance{ 0.0f };
            Stage stage{ Stage::Away };
            bool wanted{ false }, wantedFar{ false }, broken{ false };
            f64 away{ 0.0 };                     // metres to the nearest source
            std::shared_ptr<const JsonValue> memory;  // its document, when it is not in a file
            std::shared_ptr<const JsonValue> state;   // how it was left
            std::vector<std::shared_ptr<const JsonValue>> guests;  // came from other pieces while it was away
            Read now;                            // while it is here
            usize next{ 0 }, guestsRead{ 0 };
            std::shared_ptr<const JsonValue> pictures;
            usize nextPicture{ 0 };
            std::vector<std::pair<u64, ecs::EntityId>> shown;  // pictures in the scene and what they stand for
            std::vector<ecs::EntityId> roots;
            // while it leaves
            JsonValue::Array left, leftPictures, messages, hear, facts;
            JsonValue::Object components, logic;
            std::future<Read> reading;
            std::future<std::shared_ptr<const JsonValue>> closing;
        };

        struct ReadJob
        {
            Reader reader;
            std::shared_ptr<const JsonValue> memory, state;
            std::vector<std::shared_ptr<const JsonValue>> guests;
            std::string path;
            world::PartPlace place{};
            bool cell{ false };
        };
        [[nodiscard]] static Read read(const ReadJob& job);
        [[nodiscard]] ReadJob jobOf(const Part& p) const;
        void startReading(Part& p);
        void takeRead(Part& p);
        void findParts();
        void lookAround(const DVec3* viewer);
        bool spawnNext(Part& p);     // false: all of it is there now
        void arrived(Part& p);
        void startLeaving(Part& p);
        bool leaveNext(Part& p);     // false: nothing is left
        void left(Part& p);
        void leaveNow(Part& p);
        void finishClosing(Part& p);
        void settle();               // nothing half here, nothing half gone
        void dropLoose(Part& p);     // what is gone, and what hangs on something else now: that belongs to the level
        bool showNext(Part& p);
        void hidePictures(Part& p);
        void hidePicture(Part& p, u64 of);
        void bringNow(const DVec3* viewer);
        [[nodiscard]] Part* cellAt(const DVec3& at, bool make);
        void show(Part& p, const JsonValue& picture);
        void completeNow(Part& p);
        [[nodiscard]] bool takesNow(const Part& p) const noexcept { return p.stage == Stage::Here || p.stage == Stage::Arriving || (p.stage == Stage::Reading && p.wanted); }
        Part& add(u64 key);

        const GameSystems& m_s;
        std::string m_level;
        f32 m_cellSize{ 0.0f }, m_distance{ 0.0f }, m_farDistance{ 0.0f }, m_farSize{ 3.0f };
        std::vector<std::unique_ptr<Part>> m_parts;
        std::unordered_map<u64, Part*> m_byKey;
        std::vector<Part*> m_active;                                  // wanted, or not quite away
        std::unordered_map<u64, std::shared_ptr<const JsonValue>> m_waiting;  // states of parts that have not turned up yet
        std::vector<Source> m_lookedFrom;
        u32 m_sinceLook{ 0 };
        std::unordered_set<u64> m_own;  // uuids of the level's own topmost entities: they never go with a cell
        std::vector<Source> m_sources;
        StreamStats m_stats{};
        std::vector<std::shared_ptr<const JsonValue>> m_logic;  // until started()
        bool m_running{ false }, m_started{ false };
    };
}
