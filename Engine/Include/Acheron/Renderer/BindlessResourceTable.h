#pragma once

#include <Acheron/Core/Types.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Bindless Resource Table
    //
    // CPU model of a bindless descriptor table: named GPU resources are assigned
    // stable indices that shaders index directly (bindless), avoiding per-draw
    // descriptor updates. Fixed capacity with a free list.
    // ---------------------------------------------------------------------------

    class BindlessResourceTable final
    {
    public:
        void initialize(u32 capacity) noexcept;

        // Register a resource; returns its bindless index, or UINT32_MAX if full.
        u32 add(const std::string& name) noexcept;
        [[nodiscard]] bool has(const std::string& name) const noexcept;
        [[nodiscard]] u32 indexOf(const std::string& name) const noexcept;

        [[nodiscard]] u32 capacity() const noexcept { return m_capacity; }
        [[nodiscard]] u32 count() const noexcept { return static_cast<u32>(m_lookup.size()); }
        void clear() noexcept;

    private:
        std::vector<bool> m_used;
        std::vector<std::string> m_names; // index -> name (empty if free)
        std::unordered_map<std::string, u32> m_lookup;
        u32 m_capacity{ 0 };
    };
}