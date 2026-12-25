#pragma once
// =====================================================================================
// T24.3 What a game tells: quests, conversations and scenes that play by themselves.
//
//   Quests         .achquest files over the facts of the game, see Quest.h.
//   Conversations  `say` and `choice` in a script or graph. They ask here in every frame whether the line is over, so there is
//                  nothing to begin or to end: a script that is saved, loaded or stopped takes its conversation with it.
//   Cutscenes      .achcut files, see Sequence.h.
//
// What the player sees are the interfaces Talk, Cutscene and the lists "quests" and "goals": Content/Interface.
// Docs/Gameplay/Phase24.md, section T24.3.
// =====================================================================================
#include <Acheron/Core/Json.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Game/Facts.h>
#include <Acheron/Script/ScriptValue.h>
#include <Acheron/Story/Quest.h>
#include <Acheron/Story/Sequence.h>
#include <Acheron/World/GameCamera.h>
#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::content { class AssetDatabase; }
namespace acheron::entity { class EntityRuntime; }
namespace acheron::render { struct DepthOfFieldParams; struct RenderSettings; }

namespace acheron::story
{
    using ecs::EntityId;

    // "Well" and ".achquest" -> "Content/Stories/Well.achquest"; a path stays what it is.
    [[nodiscard]] std::string storyPath(std::string_view name, std::string_view extension);
    [[nodiscard]] bool isStoryPath(std::string_view path) noexcept;
    // Makes the files of Content/Stories known, so that quests are found and packed. How many there are.
    u32 scanStoryFolder(content::AssetDatabase& assets);
    // The file can be read; with the reason in `error` when not.
    [[nodiscard]] bool checkStoryFile(std::string_view path, std::string_view text, std::string& error);

    struct StoryStats
    {
        u32 quests{ 0 }, active{ 0 }, conditions{ 0 };         // conditions: looked at in this frame
        f64 milliseconds{ 0.0 }, sumMs{ 0.0 }, mostMs{ 0.0 };  // the first frames read the files and are not counted in the last two
        u32 frames{ 0 };
        u32 lines{ 0 }, answers{ 0 }, cutscenes{ 0 };          // so far
    };

    class StorySystem final : NonCopyable
    {
    public:
        StorySystem();
        ~StorySystem();
        // The entities of a level are there. `saved`: from save().
        void begin(entity::EntityRuntime& runtime, world::Scene& scene, content::AssetDatabase& assets, const JsonValue* saved = nullptr);
        void end();
        [[nodiscard]] JsonValue save() const;
        void update(f32 dt);  // at the end of EntityRuntime::tick

        // ---- quests ----
        bool beginQuest(std::string_view name);                          // false: no such quest, or it has begun already
        bool setQuest(std::string_view name, std::string_view stage);    // also "done" and "failed"
        struct GoalView { std::string text; bool reached{ false }, optional{ false }; f64 number{ 0.0 }, of{ 0.0 }; };
        struct QuestView
        {
            u64 asset{ 0 };
            std::string path, name, fact, error;
            std::shared_ptr<const Quest> quest;  // the last version that could be read
            u32 stage{ kInvalidIndex };          // kInvalidIndex: not begun
            std::vector<GoalView> goals;
            bool tooFast{ false };               // it goes round in circles
            bool live{ false };                  // it asks functions: looked at in every frame
            bool dirty{ true };                  // one of its facts has changed
            const void* source{ nullptr };       // the version that was read
            usize size{ 0 };
            std::filesystem::file_time_type written{};
        };
        [[nodiscard]] const std::vector<QuestView>& quests() const noexcept { return m_quests; }
        [[nodiscard]] const QuestView* quest(std::string_view name) const noexcept;

        // ---- conversations, for scripts ----
        // True once the player has gone on, or the time is over. `speaker`: an entity, a name, or nil for `asker`.
        [[nodiscard]] bool lineOver(EntityId asker, const script::Value& speaker, const std::string& text, u64 voice, f32 seconds);
        static constexpr i32 kNoAnswerYet = -2, kNoAnswers = -1;
        // `open`: which answers can be given now, by index. An empty question leaves the line before it on the screen.
        [[nodiscard]] i32 answerOf(EntityId asker, const script::Value& speaker, const std::string& question, std::span<const std::string> answers, std::span<const bool> open);
        struct Talk
        {
            bool active{ false }, choosing{ false };
            EntityId asker{ ecs::kNullEntity };
            std::string speaker, text;
            std::vector<std::pair<i32, std::string>> answers;  // index and text of the open ones
        };
        [[nodiscard]] const Talk& talk() const noexcept { return m_talk; }
        void next();               // the player has read it
        void choose(i32 answer);   // by index

        // ---- cutscenes ----
        bool playCutscene(std::string_view name, EntityId asker = ecs::kNullEntity);
        void stopCutscene();       // everything is where it would be at its end
        [[nodiscard]] bool inCutscene() const noexcept { return m_cut != nullptr; }
        [[nodiscard]] bool canSkip() const noexcept;
        [[nodiscard]] std::string cutscene() const;       // its path, or ""
        [[nodiscard]] f64 cutsceneTime() const noexcept;
        [[nodiscard]] const world::CameraShot* shot() const noexcept;  // null: the view is the player's
        [[nodiscard]] bool depthOfField(render::DepthOfFieldParams& out) const;
        void applyTime(render::RenderSettings& settings);  // time of day while a scene has one, and back

        [[nodiscard]] bool isTrue(const std::string& condition);  // T25.6: of facts, like those of quests: "enemies > 0"; false while there is no game

        bool enabled{ true };      // --no-story: lines pass at once, cutscenes end at once, quests stand still
        bool quiet{ false };       // no line in the log for each stage
        [[nodiscard]] const StoryStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] std::string report() const;  // for the summary of a run; empty: there was no story

    private:
        struct Cut;
        void findQuests();
        void updateQuests();
        void follow(QuestView& q);
        bool enter(QuestView& q, u32 stage);
        [[nodiscard]] script::Value evaluate(const FactExpr& e);
        void look(QuestView& q);       // at its goals
        void showQuests();
        void showTalk();
        void hideTalk();
        void updateTalk(f32 dt);
        void updateCutscene(f32 dt);
        bool openCutscene(const std::string& path, EntityId asker, const JsonValue* saved);
        void fire(f32 from, f32 to, bool skipped);
        void closeCutscene(bool skipped);
        [[nodiscard]] std::string nameOf(EntityId asker, const script::Value& speaker) const;

        entity::EntityRuntime* m_runtime{ nullptr };
        world::Scene* m_scene{ nullptr };
        content::AssetDatabase* m_assets{ nullptr };

        std::vector<QuestView> m_quests;
        usize m_scriptsSeen{ kInvalidIndex };
        u64 m_revision{ ~0ull };
        bool m_questsChanged{ true };   // their lists have to be shown again
        std::unordered_map<std::string, std::vector<u32>> m_readers;  // fact -> quests that look at it

        Talk m_talk;
        u64 m_voice{ 0 };              // T26.7: the recording of the line; it ends when the player goes on
        EntityId m_speaker{ ecs::kNullEntity };
        std::unordered_map<std::string, FactExpr> m_conditions;  // of isTrue
        bool m_asked{ false }, m_goOn{ false }, m_shown{ false };
        i32 m_answer{ kNoAnswerYet };
        f32 m_time{ 0.0f }, m_seconds{ 0.0f };

        std::unique_ptr<Cut> m_cut;
        world::CameraShot m_shot{};
        struct Clock { f32 speed{ 0.0f }, over{ 0.0f }; };
        std::optional<Clock> m_clock;   // as it was before a scene had its own time
        StoryStats m_stats{};
        u32 m_seen{ 0 };
    };

    // Self-test: calls report(ok, what) for each part.
    void checkStories(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& report);
}
