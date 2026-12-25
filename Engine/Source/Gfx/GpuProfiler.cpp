#include <Acheron/Gfx/GpuProfiler.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Core/Profiler.h>
#include <algorithm>

namespace acheron::gfx
{
    namespace
    {
        constexpr i32 queueSlot(QueueType q) noexcept
        {
            return q == QueueType::Graphics ? 0 : (q == QueueType::Compute ? 1 : -1);
        }
        constexpr QueueType slotQueue(u32 s) noexcept { return s == 0 ? QueueType::Graphics : QueueType::Compute; }
    }

    GpuProfiler::GpuProfiler(GfxDevice& device, u32 maxScopesPerFrame)
        : m_device(device), m_maxQueries(maxScopesPerFrame * 2)
    {
        const u32 total = m_maxQueries * kMaxFramesInFlight;
        for (u32 s = 0; s < kProfiledQueues; ++s)
        {
            QueueData& q = m_queues[s];
            D3D12_QUERY_HEAP_DESC qh{};
            qh.Type  = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            qh.Count = total;
            checkHr(device.native()->CreateQueryHeap(&qh, IID_PPV_ARGS(&q.heap)), "CreateQueryHeap(Timestamps)");
            setDebugName(q.heap.Get(), std::format("Acheron_Timestamps_{}", queueName(slotQueue(s))));

            const auto hp = heapProperties(D3D12_HEAP_TYPE_READBACK);
            const auto bd = bufferDesc(static_cast<u64>(total) * sizeof(u64));
            checkHr(device.native()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr, IID_PPV_ARGS(&q.readback)), "CreateCommittedResource(TimestampReadback)");
            checkHr(q.readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<u64**>(&q.mapped))), "Map(TimestampReadback)");
            for (auto& u : q.used) u.store(0);
        }
    }

    GpuProfiler::~GpuProfiler()
    {
        for (auto& q : m_queues)
        {
            if (q.readback && q.mapped) q.readback->Unmap(0, nullptr);
        }
    }

    bool GpuProfiler::allocateSegment(QueueType q, Segment& out)
    {
        const i32 qs = queueSlot(q);
        if (qs < 0) return false;
        const u32 local = m_queues[static_cast<u32>(qs)].used[m_frameSlot].fetch_add(2, std::memory_order_relaxed);
        if (local + 2 > m_maxQueries) return false;  // budget spent: skip the timing, not the work
        out.beginQuery = local;
        out.endQuery   = local + 1;
        out.begun      = false;
        out.ended      = false;
        return true;
    }

    void GpuProfiler::writeTimestamp(CommandList& cl, u32 query)
    {
        const i32 qs = queueSlot(cl.queueType());
        if (qs < 0) return;
        const u32 base = m_frameSlot * m_maxQueries;
        cl.native()->EndQuery(m_queues[static_cast<u32>(qs)].heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, base + query);
    }

    u32 GpuProfiler::beginScope(CommandList& cl, std::string_view name, u32 depth)
    {
        if (!m_enabled || queueSlot(cl.queueType()) < 0) return kInvalidIndex;
        Segment seg{};
        if (!allocateSegment(cl.queueType(), seg)) return kInvalidIndex;
        writeTimestamp(cl, seg.beginQuery);
        seg.begun = true;

        std::scoped_lock lock(m_mutex);
        auto& scopes = m_scopes[m_frameSlot];
        Scope sc{};
        sc.name  = std::string(name);
        sc.queue = cl.queueType();
        sc.depth = depth;
        sc.kind  = GpuScopeKind::Work;
        sc.segments.push_back(seg);
        scopes.push_back(std::move(sc));
        return static_cast<u32>(scopes.size() - 1);
    }

    void GpuProfiler::endScope(CommandList& cl, u32 scope)
    {
        if (scope == kInvalidIndex) return;
        {
            std::scoped_lock lock(m_mutex);
            auto& scopes = m_scopes[m_frameSlot];
            if (scope >= scopes.size()) return;
            scopes[scope].closed = true;
        }
        writeSegmentEnd(cl, scope, 0);
    }

    u32 GpuProfiler::prepareBarrierScope(std::string_view name, QueueType q)
    {
        if (!m_enabled || queueSlot(q) < 0) return kInvalidIndex;
        Segment seg{};
        if (!allocateSegment(q, seg)) return kInvalidIndex;
        std::scoped_lock lock(m_mutex);
        auto& scopes = m_scopes[m_frameSlot];
        Scope sc{};
        sc.name  = std::string(name);
        sc.queue = q;
        sc.depth = 0;
        sc.kind  = GpuScopeKind::Barrier;
        sc.segments.reserve(16);  // ~one per pass of the batch: no reallocation while recording
        sc.segments.push_back(seg);
        scopes.push_back(std::move(sc));
        return static_cast<u32>(scopes.size() - 1);
    }

    void GpuProfiler::writeSegmentBegin(CommandList& cl, u32 scope, u32 segment)
    {
        u32 query = kInvalidIndex;
        {
            std::scoped_lock lock(m_mutex);
            auto& scopes = m_scopes[m_frameSlot];
            if (scope >= scopes.size() || segment >= scopes[scope].segments.size()) return;
            Segment& seg = scopes[scope].segments[segment];
            if (seg.begun) return;
            seg.begun = true;
            query = seg.beginQuery;
        }
        writeTimestamp(cl, query);
    }

    void GpuProfiler::writeSegmentEnd(CommandList& cl, u32 scope, u32 segment)
    {
        u32 query = kInvalidIndex;
        {
            std::scoped_lock lock(m_mutex);
            auto& scopes = m_scopes[m_frameSlot];
            if (scope >= scopes.size() || segment >= scopes[scope].segments.size()) return;
            Segment& seg = scopes[scope].segments[segment];
            // The two timestamps of a segment may be written from different lists (a batch's
            // wait begins at the end of the previous batch and ends at the start of this one),
            // which record in parallel: bookkeeping is order-independent, the GPU stream order
            // makes begin < end. Only the readback needs both.
            if (seg.ended) return;
            seg.ended = true;
            query = seg.endQuery;
        }
        writeTimestamp(cl, query);
    }

    u32 GpuProfiler::beginBarrierSegment(CommandList& cl, u32 scope)
    {
        Segment seg{};
        if (!allocateSegment(cl.queueType(), seg)) return kInvalidIndex;
        seg.begun = true;
        u32 index = kInvalidIndex;
        {
            std::scoped_lock lock(m_mutex);
            auto& scopes = m_scopes[m_frameSlot];
            if (scope >= scopes.size() || scopes[scope].kind != GpuScopeKind::Barrier) return kInvalidIndex;
            auto& segments = scopes[scope].segments;
            index = static_cast<u32>(segments.size());
            segments.push_back(seg);
        }
        writeTimestamp(cl, seg.beginQuery);
        return index;
    }

    void GpuProfiler::endBarrierSegment(CommandList& cl, u32 scope, u32 segment)
    {
        writeSegmentEnd(cl, scope, segment);
    }

    void GpuProfiler::endFrame()
    {
        const u32 base = m_frameSlot * m_maxQueries;
        for (u32 s = 0; s < kProfiledQueues; ++s)
        {
            QueueData& q = m_queues[s];
            const u32 used = (std::min)(q.used[m_frameSlot].load(), m_maxQueries);
            if (used == 0) continue;
            CommandQueue& queue = m_device.queue(slotQueue(s));
            CommandList* cl = queue.acquireList();
            cl->native()->ResolveQueryData(q.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, base, used, q.readback.Get(),
                static_cast<u64>(base) * sizeof(u64));
            queue.submit(cl);
        }
    }

    void GpuProfiler::beginFrame(u32 frameSlot)
    {
        m_frameSlot = frameSlot;
        const u32 base = frameSlot * m_maxQueries;

        std::scoped_lock lock(m_mutex);
        auto& scopes = m_scopes[frameSlot];
        if (!scopes.empty())
        {
            m_results.clear();
            m_queueTotalMs.fill(0.0);
            m_queueWorkMs.fill(0.0);
            m_queueBarrierMs.fill(0.0);
            m_queueSpanMs.fill(0.0);
            m_queueEndTime.fill(0);

            std::array<u64, kProfiledQueues> origin{ UINT64_MAX, UINT64_MAX };
            for (const Scope& sc : scopes)
            {
                const u32 s = static_cast<u32>(queueSlot(sc.queue));
                for (const Segment& seg : sc.segments)
                {
                    if (!seg.begun) continue;
                    origin[s] = (std::min)(origin[s], m_queues[s].mapped[base + seg.beginQuery]);
                }
            }

            for (const Scope& sc : scopes)
            {
                const u32 s = static_cast<u32>(queueSlot(sc.queue));
                const f64 freq = static_cast<f64>(m_device.queue(sc.queue).timestampFrequency());
                ScopeResult r{};
                r.name  = sc.name;
                r.queue = sc.queue;
                r.depth = sc.depth;
                r.kind  = sc.kind;
                f64 dur = 0.0;
                f64 firstStart = -1.0;
                f64 lastEnd = 0.0;
                bool anyEnded = false;
                for (const Segment& seg : sc.segments)
                {
                    if (!seg.begun) continue;
                    const u64 t0 = m_queues[s].mapped[base + seg.beginQuery];
                    if (firstStart < 0.0) firstStart = (t0 >= origin[s]) ? static_cast<f64>(t0 - origin[s]) * 1000.0 / freq : 0.0;
                    lastEnd = (std::max)(lastEnd, (t0 >= origin[s]) ? static_cast<f64>(t0 - origin[s]) * 1000.0 / freq : 0.0);
                    if (!seg.ended) continue;
                    const u64 t1 = m_queues[s].mapped[base + seg.endQuery];
                    if (t1 < t0) continue;
                    anyEnded = true;
                    dur += static_cast<f64>(t1 - t0) * 1000.0 / freq;
                    lastEnd = (std::max)(lastEnd, (t1 >= origin[s]) ? static_cast<f64>(t1 - origin[s]) * 1000.0 / freq : 0.0);
                }
                if (firstStart < 0.0) continue;
                if (sc.kind == GpuScopeKind::Work && !sc.closed) continue;
                if (sc.kind == GpuScopeKind::Barrier && !anyEnded) continue;
                r.startMs    = firstStart;
                r.durationMs = dur;
                f64& span = m_queueSpanMs[static_cast<u32>(sc.queue)];
                span = (std::max)(span, lastEnd);
                if (r.depth == 0)
                {
                    m_queueTotalMs[static_cast<u32>(sc.queue)] += r.durationMs;
                    if (sc.kind == GpuScopeKind::Work) m_queueWorkMs[static_cast<u32>(sc.queue)] += r.durationMs;
                    else                              m_queueBarrierMs[static_cast<u32>(sc.queue)] += r.durationMs;
                }
                Profiler::instance().recordGpuSample(r.name, static_cast<f32>(r.durationMs));
                m_results.push_back(std::move(r));
            }
            LARGE_INTEGER cpuFrequency{};
            QueryPerformanceFrequency(&cpuFrequency);
            for (u32 s = 0; s < kProfiledQueues; ++s)
            {
                CommandQueue& queue = m_device.queue(slotQueue(s));
                const u32 q = static_cast<u32>(slotQueue(s));
                if (origin[s] == UINT64_MAX) continue;
                Calibration& c = m_calibration[s];
                if (c.age++ >= 64)  // the two clocks drift apart slowly
                {
                    if (FAILED(queue.native()->GetClockCalibration(&c.gpu, &c.cpu))) { c.age = ~0u; continue; }
                    c.age = 0;
                }
                const f64 sinceSync = (static_cast<f64>(origin[s]) - static_cast<f64>(c.gpu)) / static_cast<f64>(queue.timestampFrequency()) + m_queueSpanMs[q] * 0.001;
                m_queueEndTime[q] = static_cast<i64>(c.cpu) + static_cast<i64>(sinceSync * static_cast<f64>(cpuFrequency.QuadPart));
            }
        }
        // T15.1: command lists are recorded side by side, so the scopes arrive in any order. Back to the order of the GPU.
        std::stable_sort(m_results.begin(), m_results.end(), [](const ScopeResult& a, const ScopeResult& b) {
            if (a.queue != b.queue) return a.queue < b.queue;
            return a.startMs != b.startMs ? a.startMs < b.startMs : a.depth < b.depth;
        });
        scopes.clear();
        for (auto& q : m_queues) q.used[frameSlot].store(0);
    }
}
