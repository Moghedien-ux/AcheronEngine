#pragma once

#include <Acheron/Core/Types.h>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace acheron::gfx
{
    // ---------------------------------------------------------------------------------
    // ResourcePool — generational slot map with stable addresses.
    //
    // Objects live in fixed 1024-slot pages that are never moved, so get() is lock-free
    // and a reference stays valid until the handle is released. Each slot carries a
    // generation counter: a stale handle (object destroyed, slot reused) is rejected.
    // ---------------------------------------------------------------------------------
    template <typename T, typename HandleT>
    class ResourcePool
    {
    public:
        static constexpr u32 kPageBits = 10;
        static constexpr u32 kPageSize = 1u << kPageBits;
        static constexpr u32 kMaxPages = 1024;  // 1M live objects

        HandleT create(T&& obj)
        {
            std::scoped_lock lock(m_mutex);
            u32 index;
            if (!m_free.empty())
            {
                index = m_free.back();
                m_free.pop_back();
            }
            else
            {
                index = m_count.fetch_add(1, std::memory_order_acq_rel);
                const u32 page = index >> kPageBits;
                if (page >= kMaxPages) throw EngineException("ResourcePool capacity exceeded");
                if (!m_pages[page]) m_pages[page] = std::make_unique<Slot[]>(kPageSize);
            }
            Slot& s = slot(index);
            s.object = std::move(obj);
            s.alive  = true;
            ++m_alive;
            return HandleT{ index, s.generation };
        }

        [[nodiscard]] T* get(HandleT h) noexcept
        {
            if (!h.isValid() || h.index >= m_count.load(std::memory_order_acquire)) return nullptr;
            Slot& s = slot(h.index);
            return (s.alive && s.generation == h.generation) ? &s.object : nullptr;
        }

        [[nodiscard]] const T* get(HandleT h) const noexcept
        {
            return const_cast<ResourcePool*>(this)->get(h);
        }

        // Moves the object out and frees the slot (generation is bumped).
        std::optional<T> release(HandleT h)
        {
            std::scoped_lock lock(m_mutex);
            T* obj = get(h);
            if (!obj) return std::nullopt;
            Slot& s = slot(h.index);
            std::optional<T> out(std::move(s.object));
            s.object = T{};
            s.alive  = false;
            ++s.generation;
            m_free.push_back(h.index);
            --m_alive;
            return out;
        }

        template <typename Fn>
        void forEach(Fn&& fn)
        {
            const u32 count = m_count.load(std::memory_order_acquire);
            for (u32 i = 0; i < count; ++i)
            {
                Slot& s = slot(i);
                if (s.alive) fn(HandleT{ i, s.generation }, s.object);
            }
        }

        [[nodiscard]] u32 aliveCount() const noexcept { return m_alive; }

    private:
        struct Slot
        {
            T object{};
            u32 generation{ 1 };
            bool alive{ false };
        };

        Slot& slot(u32 index) noexcept { return m_pages[index >> kPageBits][index & (kPageSize - 1)]; }

        std::array<std::unique_ptr<Slot[]>, kMaxPages> m_pages{};
        std::vector<u32> m_free;
        std::atomic<u32> m_count{ 0 };
        u32 m_alive{ 0 };
        std::mutex m_mutex;
    };
}
