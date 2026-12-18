#include <Acheron/Animation/FacialRig.h>

#include <algorithm>

namespace acheron
{
    void FacialRig::setBase(const std::vector<Vec3>& baseVertices) noexcept
    {
        m_base = baseVertices;
    }

    void FacialRig::addBlendshape(const std::string& name, std::vector<Vec3> deltas)
    {
        Shape s;
        s.deltas = std::move(deltas);
        m_shapes[name] = std::move(s);
    }

    void FacialRig::setWeight(const std::string& name, f32 weight) noexcept
    {
        auto it = m_shapes.find(name);
        if (it != m_shapes.end()) it->second.weight = weight;
    }

    f32 FacialRig::weight(const std::string& name) const noexcept
    {
        auto it = m_shapes.find(name);
        return it != m_shapes.end() ? it->second.weight : 0.0f;
    }

    std::vector<Vec3> FacialRig::evaluate() const
    {
        std::vector<Vec3> out = m_base;
        const std::vector<Vec3> d = deltas();
        const size_t n = (std::min)(out.size(), d.size());
        for (size_t i = 0; i < n; ++i) out[i] += d[i];
        return out;
    }

    std::vector<Vec3> FacialRig::deltas() const
    {
        std::vector<Vec3> out(m_base.size(), Vec3::zero());
        for (const auto& kv : m_shapes)
        {
            const Shape& s = kv.second;
            if (s.weight == 0.0f) continue;
            const size_t n = (std::min)(out.size(), s.deltas.size());
            for (size_t i = 0; i < n; ++i) out[i] += s.deltas[i] * s.weight;
        }
        return out;
    }
}