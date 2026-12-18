#include <Acheron/Core/FrameProfiler.h>

#include <algorithm>
#include <numeric>
#include <queue>
#include <unordered_map>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // FrameProfiler
    // ---------------------------------------------------------------------------

    void FrameProfiler::beginFrame()
    {
        m_frameBegin = std::chrono::steady_clock::now();
        m_cpuFrameMs = 0.0f;
    }

    void FrameProfiler::endFrame()
    {
        const auto now = std::chrono::steady_clock::now();
        const f32 elapsed = std::chrono::duration<f32, std::milli>(now - m_frameBegin).count();
        m_cpuFrameMs = elapsed;
        ++m_frameIndex;
    }

    void FrameProfiler::record(
        std::vector<ScopeStat>& order,
        std::unordered_map<std::string, usize>& lookup,
        std::string_view name,
        f32 ms)
    {
        auto it = lookup.find(std::string(name));
        usize idx;
        if (it == lookup.end())
        {
            idx = order.size();
            lookup.emplace(std::string(name), idx);
            order.push_back(ScopeStat{});
            order.back().name = std::string(name);
        }
        else
        {
            idx = it->second;
        }

        ScopeStat& s = order[idx];
        s.lastMs = ms;
        s.history.push_back(ms);
        if (s.history.size() > kHistoryFrames)
            s.history.erase(s.history.begin());
        s.minMs = (std::min)(s.minMs, ms);
        s.maxMs = (std::max)(s.maxMs, ms);
        ++s.totalSamples;
        s.avgMs = std::accumulate(s.history.begin(), s.history.end(), 0.0f) / static_cast<f32>(s.history.size());
    }

    void FrameProfiler::recordCpu(std::string_view name, f32 milliseconds)
    {
        record(m_cpuOrder, m_cpuLookup, name, milliseconds);
    }

    void FrameProfiler::recordGpu(std::string_view name, f32 milliseconds)
    {
        record(m_gpuOrder, m_gpuLookup, name, milliseconds);
    }

    const FrameProfiler::ScopeStat* FrameProfiler::findCpu(std::string_view name) const
    {
        auto it = m_cpuLookup.find(std::string(name));
        return it == m_cpuLookup.end() ? nullptr : &m_cpuOrder[it->second];
    }

    const FrameProfiler::ScopeStat* FrameProfiler::findGpu(std::string_view name) const
    {
        auto it = m_gpuLookup.find(std::string(name));
        return it == m_gpuLookup.end() ? nullptr : &m_gpuOrder[it->second];
    }

    void FrameProfiler::reset()
    {
        m_cpuOrder.clear();
        m_gpuOrder.clear();
        m_cpuLookup.clear();
        m_gpuLookup.clear();
        m_frameIndex = 0;
        m_cpuFrameMs = 0.0f;
    }

    ProfileScope::~ProfileScope()
    {
        if (!m_profiler) return;
        const auto now = std::chrono::steady_clock::now();
        const f32 ms = std::chrono::duration<f32, std::milli>(now - m_begin).count();
        m_profiler->recordCpu(m_name, ms);
    }

    f32 resolveGpuTimestampMs(u64 beginTick, u64 endTick, u64 timestampFrequencyHz) noexcept
    {
        if (timestampFrequencyHz == 0 || endTick <= beginTick)
            return 0.0f;
        const f64 ticks = static_cast<f64>(endTick - beginTick);
        const f64 seconds = ticks / static_cast<f64>(timestampFrequencyHz);
        return static_cast<f32>(seconds * 1000.0);
    }

    // ---------------------------------------------------------------------------
    // FrameGraph
    // ---------------------------------------------------------------------------

    u32 FrameGraph::addResource(const FrameGraphResourceDesc& desc)
    {
        const u32 id = static_cast<u32>(m_resources.size());
        m_resources.push_back(desc);
        return id;
    }

    u32 FrameGraph::addPass(const FrameGraphPassDesc& desc)
    {
        const u32 id = static_cast<u32>(m_passes.size());
        m_passes.push_back(desc);
        return id;
    }

    bool FrameGraph::validate() const
    {
        for (const auto& p : m_passes)
        {
            for (const u32 r : p.reads)
                if (r >= m_resources.size()) return false;
            for (const u32 w : p.writes)
                if (w >= m_resources.size()) return false;
        }
        return true;
    }

    bool FrameGraph::topologicalOrder(std::vector<u32>& outPassOrder, std::string& error) const
    {
        outPassOrder.clear();
        const size_t n = m_passes.size();
        if (n == 0) return true;

        std::unordered_map<u32, size_t> producer; // resource id -> last writing pass
        for (size_t i = 0; i < n; ++i)
            for (const u32 w : m_passes[i].writes) producer[w] = i;

        std::vector<std::vector<size_t>> consumers(n);
        std::vector<size_t> indegree(n, 0);
        for (size_t i = 0; i < n; ++i)
        {
            for (const u32 r : m_passes[i].reads)
            {
                auto it = producer.find(r);
                if (it == producer.end() || it->second == i) continue;
                consumers[it->second].push_back(i);
                ++indegree[i];
            }
        }

        std::queue<size_t> ready;
        for (size_t i = 0; i < n; ++i) if (indegree[i] == 0) ready.push(i);

        size_t processed = 0;
        while (!ready.empty())
        {
            const size_t cur = ready.front();
            ready.pop();
            outPassOrder.push_back(static_cast<u32>(cur));
            ++processed;
            for (size_t c : consumers[cur])
                if (--indegree[c] == 0) ready.push(c);
        }

        if (processed != n)
        {
            error = "FrameGraph: cycle detected in pass dependencies";
            outPassOrder.clear();
            return false;
        }
        return true;
    }

    FrameGraphPlan FrameGraph::compile() const
    {
        FrameGraphPlan plan;
        const usize n = m_resources.size();
        plan.allocations.resize(n);

        constexpr u32 kNone = 0xFFFFFFFFu;
        std::vector<u32> firstPass(n, kNone);
        std::vector<u32> lastPass(n, 0);

        for (usize p = 0; p < m_passes.size(); ++p)
        {
            const auto& pass = m_passes[p];
            for (const u32 r : pass.reads)
            {
                firstPass[r] = (std::min)(firstPass[r], static_cast<u32>(p));
                lastPass[r]  = (std::max)(lastPass[r], static_cast<u32>(p));
            }
            for (const u32 w : pass.writes)
            {
                firstPass[w] = (std::min)(firstPass[w], static_cast<u32>(p));
                lastPass[w]  = (std::max)(lastPass[w], static_cast<u32>(p));
            }
        }

        for (usize i = 0; i < n; ++i)
        {
            if (firstPass[i] == kNone)
            {
                firstPass[i] = 0;
                lastPass[i]  = 0;
            }
            plan.totalVirtualBytes += m_resources[i].sizeBytes;
        }

        // Greedy interval partitioning (register-allocation style) over the
        // resource lifetimes, bucketed by resource kind so a color target is
        // never aliased with a depth target.
        struct Slot
        {
            u32  physicalId{ 0 };
            u32  lastPass{ 0 };
            FrameGraphResourceKind kind{ FrameGraphResourceKind::Color };
            u64  maxBytes{ 0 };
        };

        std::vector<usize> order(n);
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(), [&](usize a, usize b) {
            if (firstPass[a] != firstPass[b]) return firstPass[a] < firstPass[b];
            return lastPass[a] < lastPass[b];
        });

        std::vector<Slot> slots;
        for (const usize i : order)
        {
            const FrameGraphResourceDesc& res = m_resources[i];
            u32 chosen = kNone;
            for (usize s = 0; s < slots.size(); ++s)
            {
                Slot& slot = slots[s];
                if (slot.kind == res.kind && slot.lastPass < firstPass[i])
                {
                    chosen = static_cast<u32>(s);
                    slot.lastPass = lastPass[i];
                    slot.maxBytes = (std::max)(slot.maxBytes, res.sizeBytes);
                    break;
                }
            }

            if (chosen == kNone)
            {
                chosen = static_cast<u32>(slots.size());
                slots.push_back(Slot{ chosen, lastPass[i], res.kind, res.sizeBytes });
            }
            else
            {
                ++plan.aliasedResources;
            }

            FrameGraphAllocation& alloc = plan.allocations[i];
            alloc.virtualId = static_cast<u32>(i);
            alloc.physicalId = chosen;
            alloc.firstPass = firstPass[i];
            alloc.lastPass  = lastPass[i];
            alloc.name      = res.name;
            alloc.kind      = res.kind;
            alloc.sizeBytes = res.sizeBytes;
        }

        plan.physicalResourceCount = static_cast<u32>(slots.size());
        for (const auto& s : slots) plan.totalPhysicalBytes += s.maxBytes;
        return plan;
    }

    void FrameGraph::reset()
    {
        m_resources.clear();
        m_passes.clear();
    }
}