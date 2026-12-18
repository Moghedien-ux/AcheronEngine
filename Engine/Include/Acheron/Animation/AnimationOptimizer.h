#pragma once

#include <Acheron/Animation/Animation.h>
#include <Acheron/Core/Types.h>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Animation Keyframe Decimator
    //
    // Offline animation-compression tooling: greedily removes keyframes whose
    // value stays within an error tolerance of the last kept key, shrinking
    // animation memory / sampling cost while preserving the authored motion.
    // ---------------------------------------------------------------------------

    struct AnimationDecimationOptions
    {
        f32 positionError{ 0.01f };
        f32 rotationError{ 0.01f }; // 1 - |dot| tolerance
        f32 scaleError{ 0.01f };
    };

    struct AnimationDecimationReport
    {
        u32 inputKeyframes{ 0 };
        u32 outputKeyframes{ 0 };
    };

    class AnimationOptimizer final
    {
    public:
        static AnimationClip decimate(const AnimationClip& clip, const AnimationDecimationOptions& options);
        static AnimationDecimationReport countKeyframes(const AnimationClip& clip);
    };
}