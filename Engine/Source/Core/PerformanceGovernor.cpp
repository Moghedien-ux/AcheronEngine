#include <Acheron/Core/PerformanceGovernor.h>

#include <algorithm>

namespace acheron
{
    void PerformanceGovernor::update(f32 frameMs) noexcept
    {
        if (!m_emaInit)
        {
            m_emaMs = frameMs;
            m_emaInit = true;
        }
        else
        {
            m_emaMs += m_cfg.emaAlpha * (frameMs - m_emaMs);
        }

        const f32 targetMs = targetFrameMs();
        if (m_emaMs > targetMs * m_cfg.downFactor)
        {
            m_scale = (std::max)(m_cfg.minScale, m_scale - m_cfg.scaleStep);
        }
        else if (m_emaMs < targetMs * m_cfg.upFactor)
        {
            m_scale = (std::min)(m_cfg.maxScale, m_scale + m_cfg.scaleStep);
        }

        m_halfRate = (m_scale <= m_cfg.minScale + 1e-4f) && (m_emaMs > targetMs * m_cfg.downFactor);
    }

    void PerformanceGovernor::reset() noexcept
    {
        m_scale = m_cfg.maxScale;
        m_emaMs = 0.0f;
        m_halfRate = false;
        m_emaInit = false;
    }
}