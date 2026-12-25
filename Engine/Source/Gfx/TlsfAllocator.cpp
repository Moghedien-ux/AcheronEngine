#include <Acheron/Gfx/TlsfAllocator.h>
#include <algorithm>
#include <bit>

namespace acheron::gfx
{
    namespace
    {
        [[nodiscard]] inline u32 msb(u32 v) noexcept { return static_cast<u32>(std::bit_width(v)) - 1u; }
        [[nodiscard]] inline u32 lsb(u32 v) noexcept { return static_cast<u32>(std::countr_zero(v)); }
    }

    // Size classes:
    //   size <  16 : fl = 0, sl = size                    (exact bins)
    //   size >= 16 : f = floor(log2(size)); sl = top 4 bits after the MSB; fl = f - 3
    void TlsfAllocator::mapInsert(u32 size, u32& fl, u32& sl) noexcept
    {
        if (size < kSlCount)
        {
            fl = 0;
            sl = size;
            return;
        }
        const u32 f = msb(size);
        sl = (size >> (f - kSlLog2)) - kSlCount;
        fl = f - kSlLog2 + 1;
    }

    // Round the request up to the next bin boundary so that *every* block in the bin found
    // is large enough (this is what makes the search O(1) — no list walking).
    void TlsfAllocator::mapSearch(u32 size, u32& fl, u32& sl) noexcept
    {
        if (size >= kSlCount)
        {
            const u32 round = (1u << (msb(size) - kSlLog2)) - 1u;
            size = (size > 0xFFFFFFFFu - round) ? 0xFFFFFFFFu : size + round;
        }
        mapInsert(size, fl, sl);
    }

    void TlsfAllocator::reset(u32 capacity)
    {
        m_nodes.clear();
        m_spareNodes.clear();
        m_heads.fill(kNone);
        m_slBitmap.fill(0);
        m_flBitmap        = 0;
        m_capacity        = capacity;
        m_freeUnits       = 0;
        m_allocationCount = 0;

        if (capacity == 0) return;
        const u32 root = newNode();
        m_nodes[root].offset = 0;
        m_nodes[root].size   = capacity;
        insertFree(root);
    }

    void TlsfAllocator::grow(u32 capacity)
    {
        if (capacity <= m_capacity) return;
        if (m_capacity == 0) { reset(capacity); return; }
        u32 last = kNone;
        for (u32 i = 0; i < m_nodes.size(); ++i) if (m_nodes[i].alive && m_nodes[i].nextPhys == kNone) last = i;
        const u32 added = newNode();
        m_nodes[added].offset   = m_capacity;
        m_nodes[added].size     = capacity - m_capacity;
        m_nodes[added].prevPhys = last;
        m_nodes[added].used     = true;
        if (last != kNone) m_nodes[last].nextPhys = added;
        m_capacity = capacity;
        ++m_allocationCount;
        free(added);  // joins a free block before it
    }

    u32 TlsfAllocator::newNode()
    {
        u32 idx;
        if (!m_spareNodes.empty())
        {
            idx = m_spareNodes.back();
            m_spareNodes.pop_back();
            m_nodes[idx] = Node{};
        }
        else
        {
            idx = static_cast<u32>(m_nodes.size());
            m_nodes.emplace_back();
        }
        m_nodes[idx].alive = true;
        return idx;
    }

    void TlsfAllocator::releaseNode(u32 idx)
    {
        m_nodes[idx].alive = false;
        m_spareNodes.push_back(idx);
    }

    void TlsfAllocator::insertFree(u32 idx)
    {
        Node& n = m_nodes[idx];
        u32 fl, sl;
        mapInsert(n.size, fl, sl);
        const u32 bin = fl * kSlCount + sl;

        n.used     = false;
        n.prevFree = kNone;
        n.nextFree = m_heads[bin];
        if (n.nextFree != kNone) m_nodes[n.nextFree].prevFree = idx;
        m_heads[bin] = idx;

        m_slBitmap[fl] |= (1u << sl);
        m_flBitmap     |= (1u << fl);
        m_freeUnits    += n.size;
    }

    void TlsfAllocator::removeFree(u32 idx)
    {
        Node& n = m_nodes[idx];
        u32 fl, sl;
        mapInsert(n.size, fl, sl);
        const u32 bin = fl * kSlCount + sl;

        if (n.prevFree != kNone) m_nodes[n.prevFree].nextFree = n.nextFree;
        else                     m_heads[bin] = n.nextFree;
        if (n.nextFree != kNone) m_nodes[n.nextFree].prevFree = n.prevFree;

        if (m_heads[bin] == kNone)
        {
            m_slBitmap[fl] &= ~(1u << sl);
            if (m_slBitmap[fl] == 0) m_flBitmap &= ~(1u << fl);
        }
        n.prevFree = n.nextFree = kNone;
        m_freeUnits -= n.size;
    }

    u32 TlsfAllocator::findFree(u32 fl, u32 sl) const noexcept
    {
        if (fl >= kFlCount) return kNone;
        u32 slMap = m_slBitmap[fl] & (~0u << sl);
        if (slMap == 0)
        {
            const u32 flMap = (fl + 1 < 32) ? (m_flBitmap & (~0u << (fl + 1))) : 0u;
            if (flMap == 0) return kNone;
            fl    = lsb(flMap);
            slMap = m_slBitmap[fl];
        }
        sl = lsb(slMap);
        return m_heads[fl * kSlCount + sl];
    }

    TlsfAllocator::Allocation TlsfAllocator::allocate(u32 size, u32 alignment)
    {
        if (size == 0) size = 1;
        if (alignment == 0) alignment = 1;
        if (size > m_freeUnits) return {};

        // Over-request by (alignment - 1) so any block found can be aligned in place.
        const u64 request64 = static_cast<u64>(size) + (alignment - 1u);
        if (request64 > 0xFFFFFFFFull) return {};
        const u32 request = static_cast<u32>(request64);

        u32 fl, sl;
        mapSearch(request, fl, sl);
        const u32 idx = findFree(fl, sl);
        if (idx == kNone) return {};

        removeFree(idx);

        // Split leading padding off as its own free block.
        {
            Node& n = m_nodes[idx];
            const u32 aligned = ((n.offset + alignment - 1u) / alignment) * alignment;
            const u32 pad     = aligned - n.offset;
            if (pad > 0)
            {
                const u32 front = newNode();
                Node& b  = m_nodes[idx];  // re-fetch: newNode may reallocate
                Node& fr = m_nodes[front];
                fr.offset   = b.offset;
                fr.size     = pad;
                fr.prevPhys = b.prevPhys;
                fr.nextPhys = idx;
                if (b.prevPhys != kNone) m_nodes[b.prevPhys].nextPhys = front;
                b.prevPhys = front;
                b.offset  += pad;
                b.size    -= pad;
                insertFree(front);
            }
        }

        // Split the unused tail.
        {
            Node& n = m_nodes[idx];
            if (n.size > size)
            {
                const u32 tail = newNode();
                Node& b = m_nodes[idx];
                Node& t = m_nodes[tail];
                t.offset   = b.offset + size;
                t.size     = b.size - size;
                t.prevPhys = idx;
                t.nextPhys = b.nextPhys;
                if (b.nextPhys != kNone) m_nodes[b.nextPhys].prevPhys = tail;
                b.nextPhys = tail;
                b.size     = size;
                insertFree(tail);
            }
        }

        Node& n = m_nodes[idx];
        n.used = true;
        ++m_allocationCount;
        return Allocation{ n.offset, n.size, idx };
    }

    void TlsfAllocator::free(u32 idx)
    {
        if (idx >= m_nodes.size() || !m_nodes[idx].alive || !m_nodes[idx].used) return;
        --m_allocationCount;
        m_nodes[idx].used = false;

        // Coalesce with the previous physical block.
        const u32 prev = m_nodes[idx].prevPhys;
        if (prev != kNone && !m_nodes[prev].used)
        {
            removeFree(prev);
            Node& b = m_nodes[idx];
            Node& p = m_nodes[prev];
            b.offset   = p.offset;
            b.size    += p.size;
            b.prevPhys = p.prevPhys;
            if (p.prevPhys != kNone) m_nodes[p.prevPhys].nextPhys = idx;
            releaseNode(prev);
        }

        // Coalesce with the next physical block.
        const u32 next = m_nodes[idx].nextPhys;
        if (next != kNone && !m_nodes[next].used)
        {
            removeFree(next);
            Node& b = m_nodes[idx];
            Node& x = m_nodes[next];
            b.size    += x.size;
            b.nextPhys = x.nextPhys;
            if (x.nextPhys != kNone) m_nodes[x.nextPhys].prevPhys = idx;
            releaseNode(next);
        }

        insertFree(idx);
    }

    TlsfAllocator::Stats TlsfAllocator::stats() const
    {
        Stats s{};
        s.capacity        = m_capacity;
        s.freeUnits       = m_freeUnits;
        s.allocationCount = m_allocationCount;
        for (const Node& n : m_nodes)
        {
            if (n.alive && !n.used)
            {
                ++s.freeBlockCount;
                s.largestFreeBlock = (std::max)(s.largestFreeBlock, n.size);
            }
        }
        return s;
    }
}
