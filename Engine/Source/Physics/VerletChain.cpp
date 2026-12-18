#include <Acheron/Physics/VerletChain.h>

namespace acheron
{
    void VerletChain::reset(const Vec3& start, u32 segments, f32 segmentLength) noexcept
    {
        m_segLen = segmentLength;
        m_pos.clear();
        m_prev.clear();
        m_pos.reserve(segments + 1u);
        m_prev.reserve(segments + 1u);
        for (u32 i = 0; i <= segments; ++i)
        {
            const Vec3 p(start.x, start.y - static_cast<f32>(i) * segmentLength, start.z);
            m_pos.push_back(p);
            m_prev.push_back(p);
        }
    }

    void VerletChain::update(f32 dt, const Vec3& gravity, const Vec3& startAnchor,
                             const Vec3& endAnchor, bool pinnedEnd,
                             f32 damping, i32 iterations) noexcept
    {
        if (m_pos.size() < 2u || dt <= 0.0f) return;
        const f32 dt2 = dt * dt;

        m_pos[0] = startAnchor;
        m_prev[0] = startAnchor;

        for (size_t i = 1; i < m_pos.size(); ++i)
        {
            const bool tailPinned = pinnedEnd && (i + 1u == m_pos.size());
            if (tailPinned)
            {
                m_pos[i] = endAnchor;
                m_prev[i] = endAnchor;
                continue;
            }
            const Vec3 vel = (m_pos[i] - m_prev[i]) * damping;
            m_prev[i] = m_pos[i];
            m_pos[i] = m_pos[i] + vel + gravity * dt2;
        }

        for (i32 it = 0; it < iterations; ++it)
        {
            m_pos[0] = startAnchor;
            for (size_t i = 0; i + 1 < m_pos.size(); ++i)
            {
                const Vec3 d = m_pos[i + 1] - m_pos[i];
                const f32 len = d.length();
                if (len < 1e-6f) continue;
                const Vec3 correction = d * ((len - m_segLen) / len);
                if (i == 0) m_pos[i + 1] -= correction;
                else
                {
                    m_pos[i] += correction * 0.5f;
                    m_pos[i + 1] -= correction * 0.5f;
                }
            }
            m_pos[0] = startAnchor;
            if (pinnedEnd) m_pos.back() = endAnchor;
        }
    }
}