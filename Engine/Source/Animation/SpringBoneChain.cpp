#include <Acheron/Animation/SpringBoneChain.h>

namespace acheron
{
    void SpringBoneChain::reset(const std::vector<Vec3>& restPositions, f32 stiffness, f32 damping) noexcept
    {
        m_rest = restPositions;
        m_pos = restPositions;
        m_prev = restPositions;
        m_stiffness = stiffness;
        m_damping = damping;
        m_pinned.assign(restPositions.size(), false);
        if (!m_pinned.empty()) m_pinned.front() = true; // root pinned
    }

    void SpringBoneChain::update(f32 dt, const Vec3& gravity, const Vec3& wind) noexcept
    {
        if (m_pos.empty() || dt <= 0.0f) return;
        const f32 dt2 = dt * dt;

        for (size_t i = 0; i < m_pos.size(); ++i)
        {
            if (m_pinned[i]) continue;
            const Vec3 vel = (m_pos[i] - m_prev[i]) * m_damping;
            const Vec3 spring = (m_rest[i] - m_pos[i]) * m_stiffness;
            m_prev[i] = m_pos[i];
            m_pos[i] = m_pos[i] + vel + (gravity + wind + spring) * dt2;
        }
    }
}