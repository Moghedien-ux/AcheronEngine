#pragma once

#include <Acheron/Core/Types.h>
#include <chrono>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace acheron
{
    struct ProfileSample
    {
        std::string name;
        f32 durationMs{ 0.0f };
        bool isGpu{ false };
    };

    // T15.1: one section of the CPU frame, summed over frames. Sections of other threads lie next to the frame, not inside it.
    struct CpuSection
    {
        std::string name;
        u32 depth{ 0 };
        bool worker{ false };
        f64 sumMs{ 0.0 }, startMs{ 0.0 };   // startMs: sum of the starts, for the order
        u32 count{ 0 };
    };

    class Profiler final
    {
    public:
        static Profiler& instance();

        void beginFrame();
        void recordCpuSample(std::string_view name, f32 durationMs);
        void recordGpuSample(std::string_view name, f32 durationMs);
        // T15.1: a scope that ran from `start` to `end` on this thread, `depth` scopes inside others.
        void recordCpuScope(std::string_view name, std::chrono::steady_clock::time_point start, std::chrono::steady_clock::time_point end, u32 depth);
        void collectSections(bool on) { std::scoped_lock lock(m_mutex); m_collect = on; }
        [[nodiscard]] std::vector<CpuSection> sections() const;     // in the order of the frame
        [[nodiscard]] u32 sectionFrames() const noexcept { return m_sectionFrames; }
        void endFrame();

        [[nodiscard]] const std::vector<ProfileSample>& lastCpuSamples() const noexcept { return m_lastCpu; }
        [[nodiscard]] const std::vector<ProfileSample>& lastGpuSamples() const noexcept { return m_lastGpu; }
        // T17.5: locked copy for hitch attribution — scopes can be recorded from worker
        // threads (PSO warm-up, async pipeline builds) while the render thread reads.
        [[nodiscard]] std::vector<ProfileSample> copyLastCpuSamples() const
        {
            std::scoped_lock lock(m_mutex);
            return m_lastCpu;
        }
        [[nodiscard]] f32 lastTotalCpuMs() const noexcept { return m_lastTotalCpuMs; }
        [[nodiscard]] f32 lastTotalGpuMs() const noexcept { return m_lastTotalGpuMs; }

    private:
        Profiler() = default;

        mutable std::mutex m_mutex;  // T17.5: scopes record from job/warm-up threads too
        std::vector<ProfileSample> m_currentCpu;
        std::vector<ProfileSample> m_currentGpu;
        std::vector<ProfileSample> m_lastCpu;
        std::vector<ProfileSample> m_lastGpu;
        std::vector<CpuSection> m_sections;
        std::chrono::steady_clock::time_point m_frameStart{};
        std::thread::id m_frameThread{};
        bool m_collect{ false };
        u32 m_sectionFrames{ 0 };
        f32 m_lastTotalCpuMs{ 0.0f };
        f32 m_lastTotalGpuMs{ 0.0f };
    };

    class ScopedCpuTimer final
    {
    public:
        explicit ScopedCpuTimer(std::string_view name)
            : m_name(name), m_start(std::chrono::steady_clock::now()) { ++s_depth; }
        ScopedCpuTimer(const ScopedCpuTimer&) = delete;
        ScopedCpuTimer& operator=(const ScopedCpuTimer&) = delete;

        ~ScopedCpuTimer()
        {
            stop();
        }
        // T15.1: ends this section and starts the one after it.
        void next(std::string_view name)
        {
            stop();
            ++s_depth;
            m_name  = name;
            m_start = std::chrono::steady_clock::now();
        }

    private:
        void stop() { Profiler::instance().recordCpuScope(m_name, m_start, std::chrono::steady_clock::now(), --s_depth); }

        static inline thread_local u32 s_depth = 0;
        std::string_view m_name;
        std::chrono::steady_clock::time_point m_start;
    };
}

// Two-level cat so __LINE__ expands before pasting (MSVC otherwise keeps the literal
// "__LINE__" and two scopes in one function collide, C4456).
#define ACH_PROFILE_DETAIL_CAT_(a, b) a##b
#define ACH_PROFILE_DETAIL_CAT(a, b) ACH_PROFILE_DETAIL_CAT_(a, b)
#define ACH_PROFILE_SCOPE(name) ::acheron::ScopedCpuTimer ACH_PROFILE_DETAIL_CAT(_achProfileTimer_, __LINE__)(name)
