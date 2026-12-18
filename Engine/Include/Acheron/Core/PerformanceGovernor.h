#pragma once

#include <Acheron/Core/Types.h>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Performance Governor (dynamic resolution / frame pacing)
    //
    // Closed-loop controller that keeps frame time near a target by scaling the
    // internal render resolution between a min/max, and signals a half-rate
    // (30 fps) cap when the floor is reached to maintain a locked frame rate.
    // ---------------------------------------------------------------------------

    struct PerformanceGovernorConfig
    {
        f32 targetFps{ 60.0f };
        f32 minScale{ 0.50f };
        f32 maxScale{ 1.00f };
        f32 scaleStep{ 0.05f };
        f32 downFactor{ 1.08f }; // scale down when ema frame time exceeds target * this
        f32 upFactor{ 0.85f };   // scale up when ema frame time is below target * this
        f32 emaAlpha{ 0.10f };   // smoothing factor for the frame-time EMA
    };

    class PerformanceGovernor final
    {
    public:
        void configure(const PerformanceGovernorConfig& cfg) noexcept { m_cfg = cfg; m_scale = cfg.maxScale; }
        void update(f32 frameMs) noexcept;
        void reset() noexcept;

        [[nodiscard]] f32 resolutionScale() const noexcept { return m_scale; }
        [[nodiscard]] f32 emaFrameMs() const noexcept { return m_emaMs; }
        [[nodiscard]] f32 targetFrameMs() const noexcept { return 1000.0f / m_cfg.targetFps; }
        [[nodiscard]] bool halfRate() const noexcept { return m_halfRate; }
        [[nodiscard]] const PerformanceGovernorConfig& config() const noexcept { return m_cfg; }

    private:
        PerformanceGovernorConfig m_cfg{};
        f32 m_scale{ 1.0f };
        f32 m_emaMs{ 0.0f };
        bool m_halfRate{ false };
        bool m_emaInit{ false };
    };
}