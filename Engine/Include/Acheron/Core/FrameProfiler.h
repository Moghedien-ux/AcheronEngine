#pragma once

#include <Acheron/Core/Types.h>
#include <chrono>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Frame Profiler & Render Frame Graph
    //
    // Two independent, dependency-free tooling pieces used by the telemetry
    // workbench and the renderer:
    //
    //   * FrameProfiler: low-overhead CPU scope timing + GPU timestamp
    //     resolution with a rolling per-scope history (last / avg / min / max).
    //
    //   * FrameGraph: a declarative render-pass dependency graph that performs
    //     lifetime analysis and physical-resource aliasing (the same interval
    //     coloring used by AAA frame graphs to cut transient memory), producing
    //     a deterministic allocation plan.
    // ---------------------------------------------------------------------------

    class FrameProfiler final
    {
    public:
        static constexpr usize kHistoryFrames = 120;

        void beginFrame();
        void endFrame();

        // Record a CPU scope duration in milliseconds for the current frame.
        void recordCpu(std::string_view name, f32 milliseconds);
        // Record a GPU pass duration in milliseconds (e.g. resolved from timestamps).
        void recordGpu(std::string_view name, f32 milliseconds);

        struct ScopeStat
        {
            std::string name;
            f32 lastMs{ 0.0f };
            f32 avgMs{ 0.0f };
            f32 minMs{ std::numeric_limits<f32>::max() };
            f32 maxMs{ 0.0f };
            u64 totalSamples{ 0 };
            std::vector<f32> history; // ring of per-frame samples
        };

        [[nodiscard]] const std::vector<ScopeStat>& cpuStats() const noexcept { return m_cpuOrder; }
        [[nodiscard]] const std::vector<ScopeStat>& gpuStats() const noexcept { return m_gpuOrder; }
        [[nodiscard]] const ScopeStat* findCpu(std::string_view name) const;
        [[nodiscard]] const ScopeStat* findGpu(std::string_view name) const;
        [[nodiscard]] u32 frameIndex() const noexcept { return m_frameIndex; }
        [[nodiscard]] f32 cpuFrameMs() const noexcept { return m_cpuFrameMs; }

        void reset();

    private:
        void record(std::vector<ScopeStat>& order, std::unordered_map<std::string, usize>& lookup,
                    std::string_view name, f32 ms);

        std::vector<ScopeStat> m_cpuOrder;
        std::vector<ScopeStat> m_gpuOrder;
        std::unordered_map<std::string, usize> m_cpuLookup;
        std::unordered_map<std::string, usize> m_gpuLookup;
        u32  m_frameIndex{ 0 };
        f32  m_cpuFrameMs{ 0.0f };
        std::chrono::steady_clock::time_point m_frameBegin{};
    };

    // RAII CPU scope timer bound to a FrameProfiler.
    class ProfileScope final
    {
    public:
        ProfileScope(FrameProfiler& profiler, std::string_view name) noexcept
            : m_profiler(&profiler), m_name(name), m_begin(std::chrono::steady_clock::now()) {}
        ~ProfileScope();

        ProfileScope(const ProfileScope&) = delete;
        ProfileScope& operator=(const ProfileScope&) = delete;

    private:
        FrameProfiler* m_profiler;
        std::string_view m_name;
        std::chrono::steady_clock::time_point m_begin;
    };

    // Resolves a pair of D3D12 timestamp ticks into milliseconds.
    [[nodiscard]] f32 resolveGpuTimestampMs(u64 beginTick, u64 endTick, u64 timestampFrequencyHz) noexcept;

    // ---------------------------------------------------------------------------
    // Render Frame Graph
    // ---------------------------------------------------------------------------

    enum class FrameGraphResourceKind : u8
    {
        Color = 0,
        Depth,
        Buffer
    };

    struct FrameGraphResourceDesc
    {
        std::string name;
        FrameGraphResourceKind kind{ FrameGraphResourceKind::Color };
        u64  sizeBytes{ 0 };
        u32  width{ 1 };
        u32  height{ 1 };
    };

    struct FrameGraphPassDesc
    {
        std::string name;
        std::vector<u32> reads;
        std::vector<u32> writes;
    };

    struct FrameGraphAllocation
    {
        u32  virtualId{ 0 };
        u32  physicalId{ 0 };
        u32  firstPass{ 0 };
        u32  lastPass{ 0 };
        std::string name;
        FrameGraphResourceKind kind{ FrameGraphResourceKind::Color };
        u64  sizeBytes{ 0 };
    };

    struct FrameGraphPlan
    {
        std::vector<FrameGraphAllocation> allocations; // one per virtual resource
        u32  physicalResourceCount{ 0 };
        u64  totalPhysicalBytes{ 0 };
        u64  totalVirtualBytes{ 0 };
        u32  aliasedResources{ 0 }; // virtual resources that share a physical slot
    };

    class FrameGraph final
    {
    public:
        u32 addResource(const FrameGraphResourceDesc& desc);
        u32 addPass(const FrameGraphPassDesc& desc);

        // Analyze lifetimes and compute the physical aliasing plan.
        // After compile(), the graph is immutable until reset().
        [[nodiscard]] FrameGraphPlan compile() const;

        [[nodiscard]] const std::vector<FrameGraphResourceDesc>& resources() const noexcept { return m_resources; }
        [[nodiscard]] const std::vector<FrameGraphPassDesc>& passes() const noexcept { return m_passes; }
        void reset();

        // Validate that every pass read/write id refers to a real resource.
        [[nodiscard]] bool validate() const;

        // Topologically sort passes so every producer runs before its consumers.
        // Returns false (and fills error) if a dependency cycle exists.
        [[nodiscard]] bool topologicalOrder(std::vector<u32>& outPassOrder, std::string& error) const;

    private:
        std::vector<FrameGraphResourceDesc> m_resources;
        std::vector<FrameGraphPassDesc>     m_passes;
    };
}