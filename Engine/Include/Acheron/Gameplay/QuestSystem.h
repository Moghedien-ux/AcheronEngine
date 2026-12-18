#pragma once

#include <Acheron/Core/Types.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Quest / Objective System
    //
    // Tracks named objectives with progress toward a goal and a state machine
    // (Inactive -> Active -> Completed/Failed). Drives HUD trackers and events.
    // ---------------------------------------------------------------------------

    enum class QuestState : u8
    {
        Inactive = 0,
        Active,
        Completed,
        Failed
    };

    struct Quest
    {
        std::string id;
        std::string title;
        QuestState state{ QuestState::Inactive };
        i32 progress{ 0 };
        i32 goal{ 1 };
    };

    class QuestSystem final
    {
    public:
        void addQuest(const std::string& id, const std::string& title, i32 goal = 1);
        bool start(const std::string& id);
        bool progress(const std::string& id, i32 amount = 1);
        bool fail(const std::string& id);
        [[nodiscard]] bool isComplete(const std::string& id) const;
        [[nodiscard]] const Quest* find(const std::string& id) const;
        [[nodiscard]] const std::vector<Quest>& quests() const noexcept { return m_order; }

    private:
        std::unordered_map<std::string, Quest> m_quests;
        std::vector<Quest> m_order; // stable iteration order for HUD
    };
}