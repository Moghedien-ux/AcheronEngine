#pragma once
// =====================================================================================
// T14.7 — Dynamic Resolution Scaling (DRS) controller.
// Adjusts the internal render scale in quantised steps within [50%, 100%] based on the
// measured GPU graphics frame span (T18.2 profiler), with hysteresis and GPU-pipeline
// latency cooldown so the frame rate holds the target without ping-ponging or hitches.
// Off by default so deterministic tests and captures stay bit-reproducible.
// =====================================================================================

#include <Acheron/Core/Types.h>
#include <algorithm>
#include <cmath>

namespace acheron::render
{
    struct DynamicResolutionStats
    {
        bool active{ false };
        f32 targetMs{ 16.6f };
        f32 currentScale{ 1.0f };
        f32 measuredSpanMs{ 0.0f };
        f32 filteredSpanMs{ 0.0f };
        u32 adjustments{ 0 };
        u32 stepUps{ 0 };
        u32 stepDowns{ 0 };
        f32 minScaleSeen{ 1.0f };
        f32 maxScaleSeen{ 1.0f };
    };

    class DynamicResolutionController
    {
    public:
        static constexpr f32 kMinScale = 0.50f;
        static constexpr f32 kMaxScale = 1.00f;
        static constexpr f32 kStep     = 0.02f;  // 2% linear steps (~4-6% pixel count per step -> ~0.4-0.6 ms at 16.6 ms)

        [[nodiscard]] static f32 quantise(f32 scale) noexcept
        {
            const f32 clamped = std::clamp(scale, kMinScale, kMaxScale);
            const f32 steps   = std::round((clamped - kMinScale) / kStep);
            return std::clamp(kMinScale + steps * kStep, kMinScale, kMaxScale);
        }

        void reset(f32 initialScale = 1.0f) noexcept
        {
            m_scale        = quantise(initialScale);
            m_filteredMs   = 0.0f;
            m_warmupFrames = 0;
            m_cooldown     = 0;
            m_downStreak   = 0;
            m_upStreak     = 0;
            m_wasActive    = false;
            m_stats        = {};
            m_stats.currentScale = m_scale;
            m_stats.minScaleSeen = m_scale;
            m_stats.maxScaleSeen = m_scale;
        }

        // Call once per frame with the previous completed frame's measured GPU graphics frame span.
        // Returns the render scale to apply for the upcoming frame.
        [[nodiscard]] f32 update(bool enabled, f32 targetMs, f32 gpuSpanMs, f32 manualScale, bool cameraCut = false) noexcept
        {
            if (!enabled)
            {
                m_wasActive          = false;
                m_stats.active       = false;
                m_stats.targetMs     = targetMs;
                m_stats.currentScale = std::clamp(manualScale, kMinScale, kMaxScale);
                m_stats.measuredSpanMs = gpuSpanMs;
                return m_stats.currentScale;
            }

            const f32 target = std::clamp(targetMs, 2.0f, 100.0f);
            if (!m_wasActive)
            {
                reset(manualScale);
                m_wasActive = true;
            }

            m_stats.active         = true;
            m_stats.targetMs       = target;
            m_stats.measuredSpanMs = gpuSpanMs;

            if (cameraCut)
            {
                m_cooldown   = (std::max)(m_cooldown, 4u);
                m_downStreak = 0;
                m_upStreak   = 0;
            }

            // Ignore invalid/zero profiler samples during startup.
            if (gpuSpanMs <= 0.05f || !std::isfinite(gpuSpanMs))
            {
                m_stats.currentScale = m_scale;
                return m_scale;
            }

            if (m_warmupFrames < 10u)
            {
                ++m_warmupFrames;
                m_filteredMs = (m_warmupFrames == 1u) ? gpuSpanMs : (m_filteredMs * 0.65f + gpuSpanMs * 0.35f);
                m_stats.filteredSpanMs = m_filteredMs;
                m_stats.currentScale   = m_scale;
                return m_scale;
            }

            // Wait out the kMaxFramesInFlight GPU profiler ring-buffer latency after any scale step
            // so we never over-react to stale pre-change timestamps.
            if (m_cooldown > 0u)
            {
                --m_cooldown;
                if (m_cooldown == 0u)
                    m_filteredMs = gpuSpanMs;  // fresh baseline at the new resolution
                m_stats.filteredSpanMs = m_filteredMs;
                m_stats.currentScale   = m_scale;
                return m_scale;
            }

            // Exponential moving average suppresses single-frame jitter while reacting in ~2-3 frames.
            m_filteredMs = (m_filteredMs <= 0.0f) ? gpuSpanMs : (m_filteredMs * 0.60f + gpuSpanMs * 0.40f);
            m_stats.filteredSpanMs = m_filteredMs;

            // Asymmetric hysteresis deadband centered slightly below targetMs so steady-state stays
            // inside [targetMs - 0.5, targetMs + 0.5] without ping-ponging.
            const f32 downMargin = (std::min)(0.18f, target * 0.02f);
            const f32 upMargin   = (std::min)(0.38f, target * 0.045f);
            const f32 downThresh = target + downMargin;
            const f32 upThresh   = target - upMargin;

            f32 nextScale = m_scale;

            if (m_filteredMs > downThresh || gpuSpanMs > target + 0.85f)
            {
                ++m_downStreak;
                m_upStreak = 0;
                const bool panic = (gpuSpanMs > target + 0.85f) || (m_filteredMs > target + 0.50f);
                if (panic || m_downStreak >= 2u)
                {
                    // Proportional step count from area ratio, capped at 4 steps (8%) per adjustment.
                    const f32 overload  = (std::max)(m_filteredMs, gpuSpanMs);
                    const f32 ratio     = std::sqrt(target / (std::max)(overload, 0.1f));
                    const f32 idealDown = m_scale * (1.0f - ratio);
                    const i32 steps     = std::clamp(static_cast<i32>(std::round(idealDown / kStep)), 1, 4);
                    nextScale = quantise(m_scale - static_cast<f32>(steps) * kStep);
                    m_downStreak = 0;
                }
            }
            else if (m_filteredMs < upThresh && gpuSpanMs < target)
            {
                ++m_upStreak;
                m_downStreak = 0;
                // Patient ramp-up (8 frames below lower band) avoids oscillating back above target.
                if (m_upStreak >= 8u)
                {
                    nextScale  = quantise(m_scale + kStep);
                    m_upStreak = 0;
                }
            }
            else
            {
                m_downStreak = 0;
                m_upStreak   = 0;
            }

            if (std::abs(nextScale - m_scale) > 1e-4f)
            {
                if (nextScale > m_scale) ++m_stats.stepUps;
                else ++m_stats.stepDowns;
                ++m_stats.adjustments;
                m_scale    = nextScale;
                m_cooldown = 5u;  // kMaxFramesInFlight (3) + 2 settle frames
                m_stats.minScaleSeen = (std::min)(m_stats.minScaleSeen, m_scale);
                m_stats.maxScaleSeen = (std::max)(m_stats.maxScaleSeen, m_scale);
            }

            m_stats.currentScale = m_scale;
            return m_scale;
        }

        [[nodiscard]] const DynamicResolutionStats& stats() const noexcept { return m_stats; }

    private:
        f32 m_scale{ 1.0f };
        f32 m_filteredMs{ 0.0f };
        u32 m_warmupFrames{ 0 };
        u32 m_cooldown{ 0 };
        u32 m_downStreak{ 0 };
        u32 m_upStreak{ 0 };
        bool m_wasActive{ false };
        DynamicResolutionStats m_stats{};
    };
}
