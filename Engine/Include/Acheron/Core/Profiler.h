#pragma once

#include <Acheron/Core/Types.h>
#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace acheron
{
    struct ProfileSample
    {
        std::string name;
        f32 durationMs{ 0.0f };
        bool isGpu{ false };
    };

    class Profiler final
    {
    public:
        static Profiler& instance();

        void beginFrame();
        void recordCpuSample(std::string_view name, f32 durationMs);
        void recordGpuSample(std::string_view name, f32 durationMs);
        void endFrame();

        [[nodiscard]] const std::vector<ProfileSample>& lastCpuSamples() const noexcept { return m_lastCpu; }
        [[nodiscard]] const std::vector<ProfileSample>& lastGpuSamples() const noexcept { return m_lastGpu; }
        [[nodiscard]] f32 lastTotalCpuMs() const noexcept { return m_lastTotalCpuMs; }
        [[nodiscard]] f32 lastTotalGpuMs() const noexcept { return m_lastTotalGpuMs; }

    private:
        Profiler() = default;

        std::vector<ProfileSample> m_currentCpu;
        std::vector<ProfileSample> m_currentGpu;
        std::vector<ProfileSample> m_lastCpu;
        std::vector<ProfileSample> m_lastGpu;
        f32 m_lastTotalCpuMs{ 0.0f };
        f32 m_lastTotalGpuMs{ 0.0f };
    };

    class ScopedCpuTimer final
    {
    public:
        explicit ScopedCpuTimer(std::string_view name)
            : m_name(name), m_start(std::chrono::steady_clock::now()) {}

        ~ScopedCpuTimer()
        {
            const auto end = std::chrono::steady_clock::now();
            const f32 ms = std::chrono::duration<f32, std::milli>(end - m_start).count();
            Profiler::instance().recordCpuSample(m_name, ms);
        }

    private:
        std::string_view m_name;
        std::chrono::steady_clock::time_point m_start;
    };
}

#define ACH_PROFILE_SCOPE(name) ::acheron::ScopedCpuTimer _achProfileTimer_##__LINE__(name)
