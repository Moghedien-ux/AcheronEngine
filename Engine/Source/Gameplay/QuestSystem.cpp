#include <Acheron/Gameplay/QuestSystem.h>

#include <algorithm>

namespace acheron
{
    void QuestSystem::addQuest(const std::string& id, const std::string& title, i32 goal)
    {
        if (m_quests.find(id) != m_quests.end()) return;
        Quest q;
        q.id = id;
        q.title = title;
        q.goal = std::max(1, goal);
        m_quests.emplace(id, q);
        m_order.push_back(q);
    }

    bool QuestSystem::start(const std::string& id)
    {
        auto it = m_quests.find(id);
        if (it == m_quests.end()) return false;
        it->second.state = QuestState::Active;
        for (Quest& q : m_order) if (q.id == id) q.state = QuestState::Active;
        return true;
    }

    bool QuestSystem::progress(const std::string& id, i32 amount)
    {
        auto it = m_quests.find(id);
        if (it == m_quests.end() || it->second.state != QuestState::Active) return false;
        Quest& q = it->second;
        q.progress = std::min(q.goal, q.progress + std::max(0, amount));
        if (q.progress >= q.goal) q.state = QuestState::Completed;
        for (Quest& o : m_order) if (o.id == id) o = q;
        return true;
    }

    bool QuestSystem::fail(const std::string& id)
    {
        auto it = m_quests.find(id);
        if (it == m_quests.end()) return false;
        it->second.state = QuestState::Failed;
        for (Quest& q : m_order) if (q.id == id) q.state = QuestState::Failed;
        return true;
    }

    bool QuestSystem::isComplete(const std::string& id) const
    {
        auto it = m_quests.find(id);
        return it != m_quests.end() && it->second.state == QuestState::Completed;
    }

    const Quest* QuestSystem::find(const std::string& id) const
    {
        auto it = m_quests.find(id);
        return it != m_quests.end() ? &it->second : nullptr;
    }
}