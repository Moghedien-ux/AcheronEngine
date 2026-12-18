#include <Acheron/Animation/AnimationOptimizer.h>

#include <cmath>

namespace acheron
{
    namespace
    {
        template <typename T, typename Err>
        void decimateChannel(const std::vector<T>& in, std::vector<T>& out, f32 tolerance, Err err)
        {
            out.clear();
            const usize n = in.size();
            if (n == 0) return;
            if (n <= 2)
            {
                out = in;
                return;
            }
            out.push_back(in[0]);
            usize last = 0;
            for (usize i = 1; i + 1 < n; ++i)
            {
                if (err(in[i].value, in[last].value) > tolerance)
                {
                    out.push_back(in[i]);
                    last = i;
                }
            }
            out.push_back(in[n - 1]);
        }
    }

    AnimationClip AnimationOptimizer::decimate(const AnimationClip& clip, const AnimationDecimationOptions& options)
    {
        AnimationClip out = clip;
        for (BoneTrack& track : out.tracks)
        {
            std::vector<KeyframeVec3> pos = track.positions;
            decimateChannel(pos, track.positions, options.positionError,
                [](const Vec3& a, const Vec3& b) { return (a - b).length(); });
            std::vector<KeyframeQuat> rot = track.rotations;
            decimateChannel(rot, track.rotations, options.rotationError,
                [](const Quat& a, const Quat& b) { return 1.0f - std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w); });
            std::vector<KeyframeVec3> scl = track.scales;
            decimateChannel(scl, track.scales, options.scaleError,
                [](const Vec3& a, const Vec3& b) { return (a - b).length(); });
        }
        return out;
    }

    AnimationDecimationReport AnimationOptimizer::countKeyframes(const AnimationClip& clip)
    {
        AnimationDecimationReport r{};
        for (const BoneTrack& t : clip.tracks)
        {
            r.inputKeyframes += static_cast<u32>(t.positions.size() + t.rotations.size() + t.scales.size());
        }
        return r;
    }
}