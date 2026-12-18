#pragma once

#include <Acheron/Core/Types.h>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Stealth / Detection System
    //
    // Accumulates an enemy detection meter from range, view cone, line-of-sight
    // cover and player noise (open-world stealth in tall grass). At full
    // detection the enemy becomes alerted.
    // ---------------------------------------------------------------------------

    struct StealthState
    {
        f32 detection{ 0.0f };  // 0 unseen .. 1 fully detected
        bool detected{ false }; // alerted
        f32 visibility{ 0.0f }; // instantaneous 0..1 exposure this frame
    };

    class StealthSystem final
    {
    public:
        // angleToPlayerRad: angle between enemy forward and direction to player.
        // coverFactor: 0 fully exposed .. 1 fully hidden (grass/rock).
        // noise: 0 silent .. 1 loud (sprinting/attacks).
        StealthState update(f32 dt, f32 distance, f32 angleToPlayerRad, f32 coverFactor,
                            f32 noise, f32 detectRadius = 18.0f, f32 fovRad = 1.2f,
                            f32 riseSpeed = 0.85f, f32 decaySpeed = 0.45f) noexcept;

        void reset() noexcept { m_detection = 0.0f; }

    private:
        f32 m_detection{ 0.0f };
    };
}