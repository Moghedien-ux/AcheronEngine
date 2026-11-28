#pragma once

#include <Acheron/Core/Types.h>
#include <functional>
#include <mutex>
#include <typeindex>
#include <unordered_map>
#include <vector>

namespace acheron
{
    class EventBus final : NonCopyable
    {
    public:
        using SubscriptionId = u64;

        template <typename EventT>
        SubscriptionId subscribe(std::function<void(const EventT&)> handler)
        {
            std::scoped_lock lock(m_mutex);
            const SubscriptionId id = ++m_nextId;
            auto& vec = m_handlers[std::type_index(typeid(EventT))];
            vec.push_back(Entry{ id, [h = std::move(handler)](const void* ptr) {
                h(*static_cast<const EventT*>(ptr));
            }});
            return id;
        }

        template <typename EventT>
        void unsubscribe(SubscriptionId id)
        {
            std::scoped_lock lock(m_mutex);
            auto it = m_handlers.find(std::type_index(typeid(EventT)));
            if (it == m_handlers.end()) return;
            std::erase_if(it->second, [id](const Entry& e) { return e.id == id; });
        }

        template <typename EventT>
        void publish(const EventT& evt) const
        {
            std::vector<Entry> copy;
            {
                std::scoped_lock lock(m_mutex);
                auto it = m_handlers.find(std::type_index(typeid(EventT)));
                if (it == m_handlers.end()) return;
                copy = it->second;
            }
            for (const auto& entry : copy)
            {
                entry.fn(&evt);
            }
        }

    private:
        struct Entry
        {
            SubscriptionId id;
            std::function<void(const void*)> fn;
        };

        mutable std::mutex m_mutex;
        std::unordered_map<std::type_index, std::vector<Entry>> m_handlers;
        SubscriptionId m_nextId{ 0 };
    };

    // Common engine events
    struct WindowResizedEvent { u32 width; u32 height; };
    struct FileDroppedEvent   { std::string path; };
    struct CollisionEvent     { u64 entityA; u64 entityB; f32 impulse; f32 x, y, z; };
}
