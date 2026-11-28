#pragma once

#include <Acheron/Gameplay/GameplayFramework.h>

namespace game
{
    // Sample User-Derived Playable Character extending acheron::Avatar
    class SentinelAvatar : public acheron::Avatar
    {
        ACH_CLASS(SentinelAvatar, Avatar, Avatar)
    public:
        static void reflectProperties(acheron::TypeBuilder<SentinelAvatar>& b)
        {
            b.desc("User-derived armored Sentinel Avatar with double-jump, air-dash (E), and Emote Wave (H).")
             .prop("allowDoubleJump", "Allow Double Jump", &SentinelAvatar::allowDoubleJump)
             .prop("dashSpeed",       "Dash Burst Speed",  &SentinelAvatar::dashSpeed, 4.0f, 35.0f, 0.5f)
             .prop("dashCooldown",    "Dash Cooldown (s)", &SentinelAvatar::dashCooldown, 0.2f, 5.0f, 0.1f)
             .propColor("accentColor","Suit Accent Tint",  &SentinelAvatar::accentColor);
        }

        void onSpawn(acheron::GameplayContext& ctx) override;
        void onTick(acheron::GameplayContext& ctx, acheron::f32 dt) override;

        bool allowDoubleJump{ true };
        acheron::f32 dashSpeed{ 16.0f };
        acheron::f32 dashCooldown{ 1.1f };
        acheron::Vec3 accentColor{ 1.0f, 1.0f, 1.0f };

    private:
        acheron::f32 m_dashTimer{ 0.0f };
        acheron::f32 m_dashActive{ 0.0f };
        acheron::Vec3 m_dashDir{ 0.0f, 0.0f, 1.0f };
    };

    // Sample User-Derived Collectible Relic extending acheron::Vessel
    class RelicPickupVessel : public acheron::Vessel
    {
        ACH_CLASS(RelicPickupVessel, Vessel, Vessel)
    public:
        static void reflectProperties(acheron::TypeBuilder<RelicPickupVessel>& b)
        {
            b.desc("Glowing collectible Relic that awards points when approached by an Avatar.")
             .prop("pointValue",    "Point Value",      &RelicPickupVessel::pointValue, 10, 1000)
             .prop("pickupRadius",  "Pickup Radius (m)",&RelicPickupVessel::pickupRadius, 0.5f, 6.0f, 0.1f)
             .prop("bobAmplitude",  "Hover Amplitude",  &RelicPickupVessel::bobAmplitude, 0.0f, 2.0f, 0.05f)
             .prop("spinSpeed",     "Spin Speed",       &RelicPickupVessel::spinSpeed, -8.0f, 8.0f, 0.1f);
        }

        void onSpawn(acheron::GameplayContext& ctx) override;
        void onTick(acheron::GameplayContext& ctx, acheron::f32 dt) override;

        acheron::i32 pointValue{ 100 };
        acheron::f32 pickupRadius{ 1.75f };
        acheron::f32 bobAmplitude{ 0.22f };
        acheron::f32 spinSpeed{ 2.2f };

    private:
        acheron::f32 m_baseY{ 1.0f };
        bool m_collected{ false };
    };

    // Sample User-Derived Auto-Tracking Turret extending acheron::Vessel
    class TurretVessel : public acheron::Vessel
    {
        ACH_CLASS(TurretVessel, Vessel, Vessel)
    public:
        static void reflectProperties(acheron::TypeBuilder<TurretVessel>& b)
        {
            b.desc("Automated sentry beacon that tracks nearby Avatars with a visible targeting beam.")
             .prop("detectionRange", "Detection Range (m)", &TurretVessel::detectionRange, 2.0f, 40.0f, 0.5f)
             .prop("turnRate",       "Tracking Turn Rate",  &TurretVessel::turnRate, 0.5f, 15.0f, 0.2f)
             .propColor("laserColor","Beam Color",          &TurretVessel::laserColor);
        }

        void onTick(acheron::GameplayContext& ctx, acheron::f32 dt) override;

        acheron::f32 detectionRange{ 14.0f };
        acheron::f32 turnRate{ 5.0f };
        acheron::Vec3 laserColor{ 1.0f, 0.22f, 0.18f };
    };
}
