#include <Acheron/Animation/SkinnedFacial.h>

namespace acheron
{
    std::vector<Vec3> SkinnedFacialEvaluator::evaluate(const std::vector<Vec3>& base,
                                                       const std::vector<Mat4>& joints,
                                                       const std::vector<u32>& jointIndices,
                                                       const std::vector<f32>& jointWeights,
                                                       const FacialRig& rig)
    {
        const size_t vcount = base.size();
        std::vector<Vec3> out(vcount, Vec3::zero());
        const std::vector<Vec3> facial = rig.deltas();

        for (size_t i = 0; i < vcount; ++i)
        {
            Vec3 p = Vec3::zero();
            for (u32 k = 0; k < 4; ++k)
            {
                const f32 w = jointWeights[i * 4 + k];
                if (w == 0.0f) continue;
                const u32 ji = jointIndices[i * 4 + k];
                if (ji >= joints.size()) continue;
                p += joints[ji].transformPoint(base[i]) * w;
            }
            if (i < facial.size()) p += facial[i];
            out[i] = p;
        }
        return out;
    }
}