#pragma once

#include <Acheron/Animation/FacialRig.h>
#include <Acheron/Core/Types.h>
#include <string>
#include <unordered_map>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Procedural Facial Solve
    //
    // Maps high-level facial parameters (jaw, smile, brow, blink) to named
    // blendshape weights and applies them to a FacialRig. Layered over skinning
    // for expressive facial secondary animation.
    // ---------------------------------------------------------------------------

    struct FacialParams
    {
        f32 jawOpen{ 0.0f };
        f32 smile{ 0.0f };
        f32 browRaise{ 0.0f };
        f32 eyeBlink{ 0.0f };
    };

    class FacialSolve final
    {
    public:
        static std::unordered_map<std::string, f32> solve(const FacialParams& p);
        static void apply(FacialRig& rig, const FacialParams& p);
    };
}