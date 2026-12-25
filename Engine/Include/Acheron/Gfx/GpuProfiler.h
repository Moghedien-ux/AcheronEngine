#pragma once

#include <Acheron/Gfx/GfxTypes.h>
#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace acheron::gfx
{
    class GfxDevice;
    class CommandList;

    // Kind of a GPU timing scope. Pass scopes are Work; the render graph's per-batch
    // barrier scopes are Barrier (their time is reported separately from pass busy time).
    enum class GpuScopeKind : u8
    {
        Work,
        Barrier,
    };

    // ---------------------------------------------------------------------------------
    // GpuProfiler — hierarchical GPU timestamps on the graphics and async compute queues.
    // Results are available kMaxFramesInFlight frames later (no CPU/GPU sync), and are
    // also forwarded to acheron::Profiler so existing tooling shows them.
    //
    // Work scopes (passes) are a single [begin, end] timestamp pair. Barrier scopes are
    // multi-segment: each segment is its own timestamp pair and the reported duration is
    // the sum of the segments, so one named result can attribute every barrier drain and
    // cross-queue wait of a render-graph batch (segments may span command lists of the
    // same queue, e.g. the wait between two batches). Every scope fails safe: when the
    // frame's query budget is exhausted the timestamp is skipped, never the pass.
    // ---------------------------------------------------------------------------------
    class GpuProfiler : NonCopyable
    {
    public:
        struct ScopeResult
        {
            std::string name;
            QueueType queue{ QueueType::Graphics };
            u32 depth{ 0 };
            GpuScopeKind kind{ GpuScopeKind::Work };
            f64 startMs{ 0.0 };  // relative to the first timestamp of that queue in the frame
            f64 durationMs{ 0.0 };
        };

        GpuProfiler(GfxDevice& device, u32 maxScopesPerFrame);
        ~GpuProfiler();

        // Work scope (a pass): one timestamp pair around the pass's own work.
        u32 beginScope(CommandList& cl, std::string_view name, u32 depth);
        void endScope(CommandList& cl, u32 scope);

        // Barrier scope: one named result built from several timestamp segments.
        // prepareBarrierScope reserves the scope and its first segment without writing
        // anything; writeSegmentBegin/End then place those two timestamps, possibly into
        // different command lists of the same queue (end of one batch / start of the next).
        // beginBarrierSegment/endBarrierSegment add further segments inside one list.
        u32 prepareBarrierScope(std::string_view name, QueueType q);
        void writeSegmentBegin(CommandList& cl, u32 scope, u32 segment);
        void writeSegmentEnd(CommandList& cl, u32 scope, u32 segment);
        u32 beginBarrierSegment(CommandList& cl, u32 scope);  // returns the segment id or kInvalidIndex
        void endBarrierSegment(CommandList& cl, u32 scope, u32 segment);

        // GfxDevice calls these.
        void beginFrame(u32 frameSlot);   // reads back results of the frame previously in this slot
        void endFrame();                  // records resolves on each queue that wrote queries

        [[nodiscard]] const std::vector<ScopeResult>& results() const noexcept { return m_results; }
        // All accounted depth-0 time of the queue (passes + barrier scopes).
        [[nodiscard]] f64 queueTimeMs(QueueType q) const noexcept { return m_queueTotalMs[static_cast<u32>(q)]; }
        // Pass work only: barrier drains and cross-queue waits excluded.
        [[nodiscard]] f64 queueWorkMs(QueueType q) const noexcept { return m_queueWorkMs[static_cast<u32>(q)]; }
        // Barrier drains and cross-queue waits, summed over the queue's barrier scopes.
        [[nodiscard]] f64 queueBarrierMs(QueueType q) const noexcept { return m_queueBarrierMs[static_cast<u32>(q)]; }
        // First to last timestamp of the queue in the frame: includes idle gaps and cross-queue
        // waits, so with async compute it is the better measure of frame cost.
        [[nodiscard]] f64 queueSpanMs(QueueType q) const noexcept { return m_queueSpanMs[static_cast<u32>(q)]; }
        // T15.6: when the queue wrote its last timestamp of that frame, on the CPU's performance counter. 0 = unknown.
        [[nodiscard]] i64 queueEndTime(QueueType q) const noexcept { return m_queueEndTime[static_cast<u32>(q)]; }
        void setEnabled(bool e) noexcept { m_enabled = e; }
        [[nodiscard]] bool enabled() const noexcept { return m_enabled; }

    private:
        static constexpr u32 kProfiledQueues = 2;  // graphics, compute

        struct Segment
        {
            u32 beginQuery{ 0 };
            u32 endQuery{ 0 };
            bool begun{ false };
            bool ended{ false };
        };

        struct Scope
        {
            std::string name;
            QueueType queue{ QueueType::Graphics };
            u32 depth{ 0 };
            GpuScopeKind kind{ GpuScopeKind::Work };
            std::vector<Segment> segments;  // Work: exactly one; Barrier: one per timestamp pair
            bool closed{ false };
        };

        struct QueueData
        {
            ComPtr<ID3D12QueryHeap> heap;
            ComPtr<ID3D12Resource> readback;
            const u64* mapped{ nullptr };
            std::array<std::atomic<u32>, kMaxFramesInFlight> used{};
        };

        // Allocates one timestamp pair (fail-safe: returns false when the frame's budget is spent).
        bool allocateSegment(QueueType q, Segment& out);
        void writeTimestamp(CommandList& cl, u32 query);

        GfxDevice& m_device;
        u32 m_maxQueries{ 0 };
        u32 m_frameSlot{ 0 };
        bool m_enabled{ true };
        std::array<QueueData, kProfiledQueues> m_queues{};
        std::array<std::vector<Scope>, kMaxFramesInFlight> m_scopes{};
        std::mutex m_mutex;
        std::vector<ScopeResult> m_results;
        std::array<f64, kQueueCount> m_queueTotalMs{};
        std::array<f64, kQueueCount> m_queueWorkMs{};
        std::array<f64, kQueueCount> m_queueBarrierMs{};
        std::array<f64, kQueueCount> m_queueSpanMs{};
        std::array<i64, kQueueCount> m_queueEndTime{};
        struct Calibration { u64 gpu{ 0 }, cpu{ 0 }; u32 age{ ~0u }; };
        std::array<Calibration, kProfiledQueues> m_calibration{};
    };
}
