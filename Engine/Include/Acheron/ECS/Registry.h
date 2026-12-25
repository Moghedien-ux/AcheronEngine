#pragma once

#include <Acheron/ECS/ComponentNumbers.h>
#include <Acheron/ECS/Entity.h>
#include <algorithm>
#include <cassert>
#include <memory>
#include <span>
#include <tuple>
#include <typeinfo>
#include <utility>
#include <vector>

namespace acheron::ecs
{
    class IComponentPool
    {
    public:
        virtual ~IComponentPool() = default;
        virtual void removeIfPresent(EntityId e) = 0;
        virtual void clear() = 0;
        [[nodiscard]] virtual usize size() const noexcept = 0;
    };

    // Data-oriented Sparse-Set component storage: O(1) add/remove/lookup + dense contiguous iteration
    template <typename T>
    class ComponentPool final : public IComponentPool
    {
    public:
        template <typename... Args>
        T& emplace(EntityId e, Args&&... args)
        {
            if (has(e))
            {
                auto& existing = m_dense[m_sparse[e.index]];
                existing = T(std::forward<Args>(args)...);
                return existing;
            }
            if (e.index >= m_sparse.size())
            {
                m_sparse.resize(static_cast<usize>(e.index) + 1, kInvalidIndex);
            }
            const u32 denseIdx = static_cast<u32>(m_dense.size());
            m_sparse[e.index] = denseIdx;
            m_entities.push_back(e);
            m_dense.emplace_back(std::forward<Args>(args)...);
            return m_dense.back();
        }

        [[nodiscard]] bool has(EntityId e) const noexcept
        {
            if (!e.isValid() || e.index >= m_sparse.size()) return false;
            const u32 denseIdx = m_sparse[e.index];
            return denseIdx != kInvalidIndex && denseIdx < m_entities.size() && m_entities[denseIdx] == e;
        }

        [[nodiscard]] T& get(EntityId e)
        {
            assert(has(e));
            return m_dense[m_sparse[e.index]];
        }

        [[nodiscard]] const T& get(EntityId e) const
        {
            assert(has(e));
            return m_dense[m_sparse[e.index]];
        }

        [[nodiscard]] T* tryGet(EntityId e) noexcept
        {
            return has(e) ? &m_dense[m_sparse[e.index]] : nullptr;
        }

        [[nodiscard]] const T* tryGet(EntityId e) const noexcept
        {
            return has(e) ? &m_dense[m_sparse[e.index]] : nullptr;
        }

        void removeIfPresent(EntityId e) override
        {
            if (!has(e)) return;
            const u32 denseIdx = m_sparse[e.index];
            const u32 lastIdx  = static_cast<u32>(m_dense.size() - 1);

            if (denseIdx != lastIdx)
            {
                const EntityId movedEntity = m_entities[lastIdx];
                m_dense[denseIdx]    = std::move(m_dense[lastIdx]);
                m_entities[denseIdx] = movedEntity;
                m_sparse[movedEntity.index] = denseIdx;
            }

            m_dense.pop_back();
            m_entities.pop_back();
            m_sparse[e.index] = kInvalidIndex;
        }

        void clear() override
        {
            m_dense.clear();
            m_entities.clear();
            m_sparse.clear();
        }

        [[nodiscard]] usize size() const noexcept override { return m_dense.size(); }
        [[nodiscard]] const std::vector<EntityId>& entities() const noexcept { return m_entities; }
        [[nodiscard]] std::vector<T>& data() noexcept { return m_dense; }
        [[nodiscard]] const std::vector<T>& data() const noexcept { return m_dense; }

    private:
        std::vector<T> m_dense;
        std::vector<EntityId> m_entities;
        std::vector<u32> m_sparse;
    };

    class Registry final : NonCopyable
    {
    public:
        EntityId create()
        {
            u32 idx = 0;
            if (!m_freeIndices.empty())
            {
                idx = m_freeIndices.back();
                m_freeIndices.pop_back();
            }
            else
            {
                idx = static_cast<u32>(m_generations.size());
                m_generations.push_back(1);
                m_alive.push_back(false);
            }
            m_alive[idx] = true;
            const EntityId id{ idx, m_generations[idx] };
            m_aliveEntities.push_back(id);
            return id;
        }

        void destroy(EntityId e)
        {
            if (!isAlive(e)) return;
            for (auto& pool : m_pools)
            {
                if (pool) pool->removeIfPresent(e);
            }
            m_alive[e.index] = false;
            ++m_generations[e.index];
            m_freeIndices.push_back(e.index);
            std::erase(m_aliveEntities, e);
        }

        void clear()
        {
            for (auto& pool : m_pools)
            {
                if (pool) pool->clear();
            }
            m_generations.clear();
            m_alive.clear();
            m_freeIndices.clear();
            m_aliveEntities.clear();
        }

        [[nodiscard]] bool isAlive(EntityId e) const noexcept
        {
            return e.isValid() && e.index < m_generations.size() &&
                   m_alive[e.index] && m_generations[e.index] == e.generation;
        }

        [[nodiscard]] const std::vector<EntityId>& entities() const noexcept { return m_aliveEntities; }
        [[nodiscard]] usize indexCapacity() const noexcept { return m_generations.size(); }  // EntityId::index is below this
        // T15.1: the entities each<A, B>() walks, in its order (it skips those without both).
        template <typename A, typename B>
        [[nodiscard]] std::span<const EntityId> candidates() const noexcept
        {
            const auto* a = findPool<A>();
            const auto* b = findPool<B>();
            if (!a || !b) return {};
            return b->size() < a->size() ? b->entities() : a->entities();
        }
        [[nodiscard]] usize entityCount() const noexcept { return m_aliveEntities.size(); }
        template <typename T>
        [[nodiscard]] bool any() const noexcept { const ComponentPool<T>* p = findPool<T>(); return p && p->size() > 0; }  // T26.7: does anybody have one?

        template <typename T, typename... Args>
        T& emplace(EntityId e, Args&&... args)
        {
            assert(isAlive(e));
            return poolFor<T>().emplace(e, std::forward<Args>(args)...);
        }

        template <typename T>
        void remove(EntityId e)
        {
            if (auto* p = findPool<T>()) p->removeIfPresent(e);
        }

        template <typename T>
        [[nodiscard]] bool has(EntityId e) const noexcept
        {
            const auto* p = findPool<T>();
            return p && p->has(e);
        }

        template <typename T>
        [[nodiscard]] T& get(EntityId e)
        {
            return poolFor<T>().get(e);
        }

        template <typename T>
        [[nodiscard]] const T& get(EntityId e) const
        {
            const auto* p = findPool<T>();
            assert(p != nullptr);
            return p->get(e);
        }

        template <typename T>
        [[nodiscard]] T* tryGet(EntityId e) noexcept
        {
            auto* p = findPool<T>();
            return p ? p->tryGet(e) : nullptr;
        }

        template <typename T>
        [[nodiscard]] const T* tryGet(EntityId e) const noexcept
        {
            const auto* p = findPool<T>();
            return p ? p->tryGet(e) : nullptr;
        }

        // Cache-optimal multi-component iteration driven by the smallest component pool
        template <typename First, typename... Rest, typename Fn>
        void each(Fn&& fn)
        {
            auto* pFirst = findPool<First>();
            if (!pFirst || pFirst->size() == 0) return;

            std::tuple<ComponentPool<Rest>*...> restPools{ findPool<Rest>()... };
            bool allExist = true;
            std::apply([&](auto*... ps) {
                ((allExist = allExist && (ps != nullptr && ps->size() > 0)), ...);
            }, restPools);
            if (!allExist) return;

            // Find smallest pool entity list to drive iteration
            const std::vector<EntityId>* driver = &pFirst->entities();
            std::apply([&](auto*... ps) {
                (([&](auto* pool) {
                    if (pool->size() < driver->size()) driver = &pool->entities();
                }(ps)), ...);
            }, restPools);

            // Iterate over a stable copy of indices/entities if needed (fast direct scan; do not destroy inside)
            const auto& ents = *driver;
            for (usize i = 0; i < ents.size(); ++i)
            {
                const EntityId e = ents[i];
                if (!pFirst->has(e)) continue;
                bool ok = true;
                std::apply([&](auto*... ps) {
                    ((ok = ok && ps->has(e)), ...);
                }, restPools);
                if (!ok) continue;

                std::apply([&](auto*... ps) { fn(e, pFirst->get(e), ps->get(e)...); }, restPools);
            }
        }

        template <typename First, typename... Rest, typename Fn>
        void each(Fn&& fn) const
        {
            const auto* pFirst = findPool<First>();
            if (!pFirst || pFirst->size() == 0) return;

            std::tuple<const ComponentPool<Rest>*...> restPools{ findPool<Rest>()... };
            bool allExist = true;
            std::apply([&](const auto*... ps) {
                ((allExist = allExist && (ps != nullptr && ps->size() > 0)), ...);
            }, restPools);
            if (!allExist) return;

            const std::vector<EntityId>* driver = &pFirst->entities();
            std::apply([&](const auto*... ps) {
                (([&](const auto* pool) {
                    if (pool->size() < driver->size()) driver = &pool->entities();
                }(ps)), ...);
            }, restPools);

            const auto& ents = *driver;
            for (usize i = 0; i < ents.size(); ++i)
            {
                const EntityId e = ents[i];
                if (!pFirst->has(e)) continue;
                bool ok = true;
                std::apply([&](const auto*... ps) {
                    ((ok = ok && ps->has(e)), ...);
                }, restPools);
                if (!ok) continue;

                std::apply([&](auto*... ps) { fn(e, pFirst->get(e), ps->get(e)...); }, restPools);
            }
        }

    private:
        // T15.1: a number per component type instead of a map by type name: a lookup is one array access.
        template <typename T>
        static u32 poolIndex() noexcept
        {
            static const u32 index = ComponentNumbers::instance().of(typeid(T).raw_name());
            return index;
        }

        template <typename T>
        ComponentPool<T>& poolFor()
        {
            const u32 i = poolIndex<T>();
            if (i >= m_pools.size()) m_pools.resize(static_cast<usize>(i) + 1);
            if (!m_pools[i]) m_pools[i] = std::make_unique<ComponentPool<T>>();
            return *static_cast<ComponentPool<T>*>(m_pools[i].get());
        }

        template <typename T>
        ComponentPool<T>* findPool() noexcept
        {
            const u32 i = poolIndex<T>();
            return i < m_pools.size() ? static_cast<ComponentPool<T>*>(m_pools[i].get()) : nullptr;
        }

        template <typename T>
        const ComponentPool<T>* findPool() const noexcept
        {
            const u32 i = poolIndex<T>();
            return i < m_pools.size() ? static_cast<const ComponentPool<T>*>(m_pools[i].get()) : nullptr;
        }

        std::vector<u32> m_generations;
        std::vector<bool> m_alive;
        std::vector<u32> m_freeIndices;
        std::vector<EntityId> m_aliveEntities;
        std::vector<std::unique_ptr<IComponentPool>> m_pools;  // by poolIndex
    };
}
