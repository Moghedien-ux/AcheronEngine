#include "CombatDemo.h"
#include "EditorApp.h"
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/CameraShake.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/FighterClips.h>
#include <Acheron/World/Morph.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace acheron::editor
{
    using namespace content;
    using namespace world;

    namespace
    {
        constexpr const char* kCombatStrikeClip    = "builtin://anim/creature_staff_strike";
        constexpr const char* kMatCourtyardStone   = "builtin://material/Combat Courtyard Stone";
        constexpr const char* kMatPillarStone      = "builtin://material/Combat Pillar Stone";
        constexpr const char* kMatStaffBronze      = "builtin://material/Combat Staff Bronze";
        constexpr const char* kMatStaffCore        = "builtin://material/Combat Staff Core";
        constexpr const char* kMatBrazierCoals     = "builtin://material/Combat Brazier Coals";

        f32 smoothstep(f32 a, f32 b, f32 x) noexcept
        {
            const f32 t = std::clamp((x - a) / (std::max)(b - a, 1e-6f), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        f32 easeInOutCubic(f32 u) noexcept
        {
            u = std::clamp(u, 0.0f, 1.0f);
            return u < 0.5f ? 4.0f * u * u * u : 1.0f - std::pow(-2.0f * u + 2.0f, 3.0f) * 0.5f;
        }

        Quat turn(const Vec3& axis, f32 deg) noexcept
        {
            return Quat::fromAxisAngle(axis.normalized(), deg * kDegToRad);
        }

        // Procedural 9.0-second staff-strike combat animation clip on the Creature skeleton,
        // complete with AnimEvent triggers ("charge_start", "trail_start", "staff_impact", "trail_end").
        AnimClipAsset makeCreatureStaffStrikeClip(const SkeletonAsset& skel)
        {
            AnimClipAsset clip{};
            clip.name     = "Creature Staff Strike";
            clip.duration = CombatDemo::kCycleSeconds;
            clip.looping  = true;

            const usize nBones = skel.bones.size();
            clip.tracks.resize(nBones);
            for (usize b = 0; b < nBones; ++b)
            {
                clip.tracks[b].boneIndex = static_cast<i32>(b);
                clip.tracks[b].boneName  = skel.bones[b].name;
            }

            const auto idx = [&](const char* name) -> i32 { return skel.findBone(name); };
            const i32 bHips      = idx("Hips");
            const i32 bSpine1    = idx("Spine1");
            const i32 bSpine2    = idx("Spine2");
            const i32 bChest     = idx("Chest");
            const i32 bNeck      = idx("Neck");
            const i32 bHead      = idx("Head");
            const i32 bJaw       = idx("Jaw");
            const i32 bClavR     = idx("ClavicleR");
            const i32 bUpperArmR = idx("UpperArmR");
            const i32 bForearmR  = idx("ForearmR");
            const i32 bHandR     = idx("HandR");
            const i32 bClavL     = idx("ClavicleL");
            const i32 bUpperArmL = idx("UpperArmL");
            const i32 bForearmL  = idx("ForearmL");
            const i32 bHandL     = idx("HandL");
            const i32 bThighR    = idx("ThighR");
            const i32 bShinR     = idx("ShinR");
            const i32 bFootR     = idx("FootR");
            const i32 bThighL    = idx("ThighL");
            const i32 bShinL     = idx("ShinL");
            const i32 bFootL     = idx("FootL");

            const Vec3 restHips = bHips >= 0 ? skel.bones[static_cast<usize>(bHips)].restPosition : Vec3{ 0, 0.88f, 0 };

            // Keyframe pose parameters (evaluated smoothly over the 9.0 s combat arc)
            struct PoseParams
            {
                Vec3 hipsOff{};
                f32 hipsYaw{ 0 }, spinePitch{ 0 }, spineYaw{ 0 }, spineRoll{ 0 };
                f32 headPitch{ 0 }, headYaw{ 0 }, jawOpen{ 0 };
                // Right arm (drives the staff!)
                f32 rClavZ{ 0 }, rArmX{ 0 }, rArmY{ 0 }, rArmZ{ 0 };
                f32 rForeX{ 0 }, rForeY{ 0 }, rForeZ{ 0 };
                f32 rHandX{ 0 }, rHandY{ 0 }, rHandZ{ 0 };
                // Left arm (counter-balance / two-hand support pose, refined by HandL IK)
                f32 lArmX{ 0 }, lArmY{ 0 }, lArmZ{ 0 };
                f32 lForeX{ 0 }, lForeZ{ 0 };
                // Legs (planted martial lunge)
                f32 rThighX{ 0 }, rThighY{ 0 }, rShinX{ 0 }, rFootX{ 0 };
                f32 lThighX{ 0 }, lThighY{ 0 }, lShinX{ 0 }, lFootX{ 0 };
                f32 tailWhip{ 0 };
            };

            auto lerpP = [](const PoseParams& a, const PoseParams& b, f32 t) -> PoseParams {
                auto L = [t](f32 x, f32 y) { return x + (y - x) * t; };
                PoseParams o{};
                o.hipsOff    = Vec3::lerp(a.hipsOff, b.hipsOff, t);
                o.hipsYaw    = L(a.hipsYaw, b.hipsYaw);
                o.spinePitch = L(a.spinePitch, b.spinePitch);
                o.spineYaw   = L(a.spineYaw, b.spineYaw);
                o.spineRoll  = L(a.spineRoll, b.spineRoll);
                o.headPitch  = L(a.headPitch, b.headPitch);
                o.headYaw    = L(a.headYaw, b.headYaw);
                o.jawOpen    = L(a.jawOpen, b.jawOpen);
                o.rClavZ     = L(a.rClavZ, b.rClavZ);
                o.rArmX      = L(a.rArmX, b.rArmX);
                o.rArmY      = L(a.rArmY, b.rArmY);
                o.rArmZ      = L(a.rArmZ, b.rArmZ);
                o.rForeX     = L(a.rForeX, b.rForeX);
                o.rForeY     = L(a.rForeY, b.rForeY);
                o.rForeZ     = L(a.rForeZ, b.rForeZ);
                o.rHandX     = L(a.rHandX, b.rHandX);
                o.rHandY     = L(a.rHandY, b.rHandY);
                o.rHandZ     = L(a.rHandZ, b.rHandZ);
                o.lArmX      = L(a.lArmX, b.lArmX);
                o.lArmY      = L(a.lArmY, b.lArmY);
                o.lArmZ      = L(a.lArmZ, b.lArmZ);
                o.lForeX     = L(a.lForeX, b.lForeX);
                o.lForeZ     = L(a.lForeZ, b.lForeZ);
                o.rThighX    = L(a.rThighX, b.rThighX);
                o.rThighY    = L(a.rThighY, b.rThighY);
                o.rShinX     = L(a.rShinX, b.rShinX);
                o.rFootX     = L(a.rFootX, b.rFootX);
                o.lThighX    = L(a.lThighX, b.lThighX);
                o.lThighY    = L(a.lThighY, b.lThighY);
                o.lShinX     = L(a.lShinX, b.lShinX);
                o.lFootX     = L(a.lFootX, b.lFootX);
                o.tailWhip   = L(a.tailWhip, b.tailWhip);
                return o;
            };

            // 1. Martial Ready Stance (t = 0.0 & 9.0): crouched, staff poised upright-diagonal, left fist guard
            PoseParams pStance{};
            pStance.hipsOff    = { 0.0f, -0.10f, 0.0f };
            pStance.hipsYaw    = 16.0f;
            pStance.spinePitch = 15.0f; pStance.spineYaw = 10.0f; pStance.spineRoll = -3.0f;
            pStance.headPitch  = -12.0f; pStance.headYaw = -22.0f; pStance.jawOpen = 2.0f;
            pStance.rClavZ     = 4.0f;
            pStance.rArmX      = -24.0f; pStance.rArmY = -30.0f; pStance.rArmZ = -20.0f;
            pStance.rForeX     = -34.0f; pStance.rForeY = -12.0f; pStance.rForeZ = 22.0f;
            pStance.rHandX     = -28.0f; pStance.rHandY = 10.0f;  pStance.rHandZ = 14.0f;
            pStance.lArmX      = -22.0f; pStance.lArmY = 18.0f;   pStance.lArmZ = 28.0f;
            pStance.lForeX     = -46.0f; pStance.lForeZ = -12.0f;
            pStance.rThighX    = -24.0f; pStance.rThighY = 12.0f; pStance.rShinX = 44.0f; pStance.rFootX = -18.0f;
            pStance.lThighX    = -16.0f; pStance.lThighY = -14.0f; pStance.lShinX = 32.0f; pStance.lFootX = -14.0f;
            pStance.tailWhip   = 0.0f;

            // 2. Coiled Charge (t = 1.95): pulls staff low-right and coils torso back
            PoseParams pCoil = pStance;
            pCoil.hipsOff    = { 0.05f, -0.15f, -0.08f };
            pCoil.hipsYaw    = 28.0f;
            pCoil.spinePitch = 12.0f; pCoil.spineYaw = 26.0f; pCoil.spineRoll = -8.0f;
            pCoil.headPitch  = -8.0f; pCoil.headYaw = -42.0f; pCoil.jawOpen = 6.0f;
            pCoil.rClavZ     = 14.0f;
            pCoil.rArmX      = 10.0f;  pCoil.rArmY = 14.0f;  pCoil.rArmZ = 14.0f;
            pCoil.rForeX     = -24.0f; pCoil.rForeY = -10.0f; pCoil.rForeZ = 32.0f;
            pCoil.rHandX     = -18.0f; pCoil.rHandY = 6.0f;   pCoil.rHandZ = 18.0f;
            pCoil.lArmX      = -34.0f; pCoil.lArmY = 24.0f;   pCoil.lArmZ = 18.0f;
            pCoil.lForeX     = -52.0f; pCoil.lForeZ = -8.0f;
            pCoil.rThighX    = -18.0f; pCoil.rShinX = 38.0f;  pCoil.rFootX = -16.0f;
            pCoil.lThighX    = -28.0f; pCoil.lShinX = 50.0f;  pCoil.lFootX = -20.0f;
            pCoil.tailWhip   = -1.0f;

            // 3. Towering Overhead Apex (t = 3.00): rises tall, staff hoisted high behind head!
            PoseParams pApex{};
            pApex.hipsOff    = { 0.0f, 0.04f, -0.04f };
            pApex.hipsYaw    = 20.0f;
            pApex.spinePitch = -18.0f; pApex.spineYaw = 22.0f; pApex.spineRoll = -6.0f;
            pApex.headPitch  = 12.0f;  pApex.headYaw = -28.0f; pApex.jawOpen = 14.0f;
            pApex.rClavZ     = 26.0f;
            pApex.rArmX      = -34.0f; pApex.rArmY = -18.0f; pApex.rArmZ = 106.0f;
            pApex.rForeX     = -20.0f; pApex.rForeY = -6.0f; pApex.rForeZ = 14.0f;
            pApex.rHandX     = -28.0f; pApex.rHandY = 0.0f;  pApex.rHandZ = 8.0f;
            pApex.lArmX      = -18.0f; pApex.lArmY = -12.0f; pApex.lArmZ = 14.0f;
            pApex.lForeX     = -54.0f; pApex.lForeZ = -10.0f;
            pApex.rThighX    = -10.0f; pApex.rThighY = 8.0f;  pApex.rShinX = 18.0f; pApex.rFootX = -8.0f;
            pApex.lThighX    = -14.0f; pApex.lThighY = -10.0f; pApex.lShinX = 24.0f; pApex.lFootX = -10.0f;
            pApex.tailWhip   = -0.6f;

            // 4. Mid-Swing Whip (t = 3.30): blazing downward arc, body surging forward
            PoseParams pMidSwing{};
            pMidSwing.hipsOff    = { -0.02f, -0.08f, 0.14f };
            pMidSwing.hipsYaw    = -4.0f;
            pMidSwing.spinePitch = 16.0f; pMidSwing.spineYaw = -4.0f; pMidSwing.spineRoll = 4.0f;
            pMidSwing.headPitch  = -8.0f; pMidSwing.headYaw = 4.0f;   pMidSwing.jawOpen = 18.0f;
            pMidSwing.rClavZ     = 8.0f;
            pMidSwing.rArmX      = -64.0f; pMidSwing.rArmY = -36.0f; pMidSwing.rArmZ = 34.0f;
            pMidSwing.rForeX     = -8.0f;  pMidSwing.rForeY = 0.0f;  pMidSwing.rForeZ = 4.0f;
            pMidSwing.rHandX     = 14.0f;  pMidSwing.rHandY = 0.0f;  pMidSwing.rHandZ = -6.0f;
            pMidSwing.lArmX      = 18.0f;  pMidSwing.lArmY = -28.0f; pMidSwing.lArmZ = 18.0f;
            pMidSwing.lForeX     = -28.0f; pMidSwing.lForeZ = -10.0f;
            pMidSwing.rThighX    = -32.0f; pMidSwing.rThighY = 8.0f; pMidSwing.rShinX = 48.0f; pMidSwing.rFootX = -14.0f;
            pMidSwing.lThighX    = -10.0f; pMidSwing.lThighY = -8.0f; pMidSwing.lShinX = 26.0f; pMidSwing.lFootX = -12.0f;
            pMidSwing.tailWhip   = 0.8f;

            // 5. Ground Impact Slam (t = 3.55 .. 5.50): deep explosive lunge, staff head SLAMMED into stone floor!
            PoseParams pImpact{};
            pImpact.hipsOff    = { -0.03f, -0.25f, 0.30f };
            pImpact.hipsYaw    = -16.0f;
            pImpact.spinePitch = 38.0f; pImpact.spineYaw = -14.0f; pImpact.spineRoll = 6.0f;
            pImpact.headPitch  = -24.0f; pImpact.headYaw = 22.0f;  pImpact.jawOpen = 16.0f;
            pImpact.rClavZ     = -12.0f;
            pImpact.rArmX      = -34.0f; pImpact.rArmY = -30.0f; pImpact.rArmZ = -32.0f;
            pImpact.rForeX     = 8.0f;   pImpact.rForeY = -6.0f; pImpact.rForeZ = 8.0f;
            pImpact.rHandX     = 42.0f;  pImpact.rHandY = 4.0f;  pImpact.rHandZ = -10.0f;
            pImpact.lArmX      = 32.0f;  pImpact.lArmY = -36.0f; pImpact.lArmZ = 24.0f;
            pImpact.lForeX     = -24.0f; pImpact.lForeZ = -12.0f;
            pImpact.rThighX    = -46.0f; pImpact.rThighY = 10.0f; pImpact.rShinX = 76.0f; pImpact.rFootX = -26.0f;
            pImpact.lThighX    = 10.0f;  pImpact.lThighY = -14.0f; pImpact.lShinX = 36.0f; pImpact.lFootX = -32.0f;
            pImpact.tailWhip   = 1.2f;

            // 6. Heroic Recovery Rise (t = 7.05): pulling staff free, proud upright chest
            PoseParams pRecover = pStance;
            pRecover.hipsOff    = { 0.0f, -0.04f, 0.08f };
            pRecover.hipsYaw    = 4.0f;
            pRecover.spinePitch = 6.0f; pRecover.spineYaw = 4.0f;
            pRecover.headPitch  = -6.0f; pRecover.headYaw = -6.0f; pRecover.jawOpen = 3.0f;
            pRecover.rArmX      = -30.0f; pRecover.rArmY = -36.0f; pRecover.rArmZ = -6.0f;
            pRecover.rForeX     = -32.0f; pRecover.rForeZ = 20.0f;
            pRecover.rHandX     = -18.0f; pRecover.rHandZ = 14.0f;
            pRecover.rThighX    = -16.0f; pRecover.rShinX = 30.0f; pRecover.rFootX = -12.0f;
            pRecover.lThighX    = -12.0f; pRecover.lShinX = 24.0f; pRecover.lFootX = -10.0f;
            pRecover.tailWhip   = 0.25f;

            constexpr u32 kKeys = 180; // 20 Hz dense keyframes over 9.0 s
            for (u32 k = 0; k <= kKeys; ++k)
            {
                const f32 ph = static_cast<f32>(k) / static_cast<f32>(kKeys);
                const f32 t  = ph * clip.duration;
                const f32 tEval = (k == kKeys) ? 0.0f : t;

                PoseParams p{};
                if (tEval < 1.10f)
                {
                    // Breathing martial stance
                    p = pStance;
                    const f32 br = std::sin(tEval * kTwoPi * 0.65f);
                    p.hipsOff.y  += br * 0.012f;
                    p.spinePitch += br * 1.5f;
                    p.rArmZ      += br * 1.8f;
                }
                else if (tEval < 1.95f)
                {
                    p = lerpP(pStance, pCoil, easeInOutCubic((tEval - 1.10f) / 0.85f));
                }
                else if (tEval < 3.00f)
                {
                    p = lerpP(pCoil, pApex, easeInOutCubic((tEval - 1.95f) / 1.05f));
                }
                else if (tEval < 3.30f)
                {
                    const f32 u = (tEval - 3.00f) / 0.30f;
                    p = lerpP(pApex, pMidSwing, u * u); // accelerating launch
                }
                else if (tEval < 3.55f)
                {
                    const f32 u = (tEval - 3.30f) / 0.25f;
                    p = lerpP(pMidSwing, pImpact, smoothstep(0.0f, 1.0f, u));
                }
                else if (tEval < 5.55f)
                {
                    // Impact recoil settle + heavy breathing hold
                    p = pImpact;
                    const f32 post = tEval - 3.55f;
                    const f32 recoil = std::exp(-post * 5.5f) * std::sin(post * 18.0f);
                    const f32 heave  = std::sin(post * 4.2f);
                    p.hipsOff.y  += -0.028f * std::exp(-post * 4.0f) + heave * 0.008f;
                    p.spinePitch += recoil * 4.5f + heave * 1.8f;
                    p.headPitch  += -recoil * 3.0f;
                    p.jawOpen     = std::lerp(16.0f, 5.0f, smoothstep(0.4f, 1.8f, post));
                }
                else if (tEval < 7.20f)
                {
                    p = lerpP(pImpact, pRecover, easeInOutCubic((tEval - 5.55f) / 1.65f));
                }
                else
                {
                    p = lerpP(pRecover, pStance, easeInOutCubic((tEval - 7.20f) / (clip.duration - 7.20f)));
                }

                std::vector<Quat> q(nBones, Quat::identity());
                if (bHips >= 0)      q[static_cast<usize>(bHips)]      = turn({ 0, 1, 0 }, p.hipsYaw);
                if (bSpine1 >= 0)    q[static_cast<usize>(bSpine1)]    = turn({ 1, 0, 0 }, p.spinePitch * 0.36f) * turn({ 0, 1, 0 }, p.spineYaw * 0.35f) * turn({ 0, 0, 1 }, p.spineRoll * 0.4f);
                if (bSpine2 >= 0)    q[static_cast<usize>(bSpine2)]    = turn({ 1, 0, 0 }, p.spinePitch * 0.34f) * turn({ 0, 1, 0 }, p.spineYaw * 0.35f) * turn({ 0, 0, 1 }, p.spineRoll * 0.35f);
                if (bChest >= 0)     q[static_cast<usize>(bChest)]     = turn({ 1, 0, 0 }, p.spinePitch * 0.30f) * turn({ 0, 1, 0 }, p.spineYaw * 0.30f) * turn({ 0, 0, 1 }, p.spineRoll * 0.25f);
                if (bNeck >= 0)      q[static_cast<usize>(bNeck)]      = turn({ 1, 0, 0 }, p.headPitch * 0.35f) * turn({ 0, 1, 0 }, p.headYaw * 0.35f);
                if (bHead >= 0)      q[static_cast<usize>(bHead)]      = turn({ 1, 0, 0 }, p.headPitch * 0.65f) * turn({ 0, 1, 0 }, p.headYaw * 0.65f);
                if (bJaw >= 0)       q[static_cast<usize>(bJaw)]       = turn({ 1, 0, 0 }, p.jawOpen);

                if (bClavR >= 0)     q[static_cast<usize>(bClavR)]     = turn({ 0, 0, 1 }, p.rClavZ);
                if (bUpperArmR >= 0) q[static_cast<usize>(bUpperArmR)] = turn({ 0, 1, 0 }, p.rArmY) * turn({ 1, 0, 0 }, p.rArmX) * turn({ 0, 0, 1 }, p.rArmZ);
                if (bForearmR >= 0)  q[static_cast<usize>(bForearmR)]  = turn({ 0, 1, 0 }, p.rForeY) * turn({ 1, 0, 0 }, p.rForeX) * turn({ 0, 0, 1 }, p.rForeZ);
                if (bHandR >= 0)     q[static_cast<usize>(bHandR)]     = turn({ 0, 1, 0 }, p.rHandY) * turn({ 1, 0, 0 }, p.rHandX) * turn({ 0, 0, 1 }, p.rHandZ);

                if (bClavL >= 0)     q[static_cast<usize>(bClavL)]     = turn({ 0, 0, 1 }, -p.rClavZ * 0.45f);
                if (bUpperArmL >= 0) q[static_cast<usize>(bUpperArmL)] = turn({ 0, 1, 0 }, p.lArmY) * turn({ 1, 0, 0 }, p.lArmX) * turn({ 0, 0, 1 }, p.lArmZ);
                if (bForearmL >= 0)  q[static_cast<usize>(bForearmL)]  = turn({ 1, 0, 0 }, p.lForeX) * turn({ 0, 0, 1 }, p.lForeZ);
                if (bHandL >= 0)     q[static_cast<usize>(bHandL)]     = turn({ 0, 0, 1 }, -10.0f);

                if (bThighR >= 0)    q[static_cast<usize>(bThighR)]    = turn({ 0, 1, 0 }, p.rThighY) * turn({ 1, 0, 0 }, p.rThighX);
                if (bShinR >= 0)     q[static_cast<usize>(bShinR)]     = turn({ 1, 0, 0 }, p.rShinX);
                if (bFootR >= 0)     q[static_cast<usize>(bFootR)]     = turn({ 1, 0, 0 }, p.rFootX);
                if (bThighL >= 0)    q[static_cast<usize>(bThighL)]    = turn({ 0, 1, 0 }, p.lThighY) * turn({ 1, 0, 0 }, p.lThighX);
                if (bShinL >= 0)     q[static_cast<usize>(bShinL)]     = turn({ 1, 0, 0 }, p.lShinX);
                if (bFootL >= 0)     q[static_cast<usize>(bFootL)]     = turn({ 1, 0, 0 }, p.lFootX);

                // Firm finger grip curled around staff shaft (both hands)
                const char* fNames[4] = { "Index", "Middle", "Ring", "Little" };
                for (i32 side = 0; side < 2; ++side)
                {
                    const char tag = side ? 'L' : 'R';
                    const f32 gripDeg = side ? 58.0f : 74.0f;
                    const Vec3 curlAxis = side ? Vec3{ 0.0f, 0.0f, -1.0f } : Vec3{ 0.0f, 0.0f, 1.0f };
                    for (int f = 0; f < 4; ++f)
                    {
                        for (int j = 0; j < 3; ++j)
                        {
                            const i32 fb = skel.findBone(std::format("{}{}{}", fNames[f], j + 1, tag));
                            if (fb >= 0) q[static_cast<usize>(fb)] = turn(curlAxis, gripDeg * (0.75f + 0.18f * static_cast<f32>(j)));
                        }
                    }
                    for (int j = 0; j < 3; ++j)
                    {
                        const i32 tb = skel.findBone(std::format("Thumb{}{}", j + 1, tag));
                        if (tb >= 0) q[static_cast<usize>(tb)] = turn({ 0, 1, 0 }, (side ? 1.0f : -1.0f) * (24.0f + 12.0f * j));
                    }
                }

                // Dynamic sweeping tail for balance & dramatic silhouette
                for (int i = 0; i < 8; ++i)
                {
                    const i32 tb = skel.findBone(std::format("Tail{}", i + 1));
                    if (tb < 0) continue;
                    const f32 a = ph * kTwoPi * 2.0f - static_cast<f32>(i) * 0.45f;
                    const f32 amp = 8.0f + 1.8f * static_cast<f32>(i);
                    q[static_cast<usize>(tb)] =
                        turn({ 0, 1, 0 }, std::sin(a) * amp + p.tailWhip * (5.5f + 1.4f * static_cast<f32>(i))) *
                        turn({ 1, 0, 0 }, std::cos(a * 0.7f) * 5.0f - p.tailWhip * 3.5f);
                }

                for (usize b = 0; b < nBones; ++b)
                    clip.tracks[b].rotations.push_back({ t, q[b].normalized() });
                if (bHips >= 0)
                    clip.tracks[static_cast<usize>(bHips)].positions.push_back({ t, restHips + p.hipsOff });
            }

            // Fierce facial morph tracks (T13.6) synchronized with the wind-up and strike roar
            auto addMorph = [&](const char* name, std::initializer_list<KeyframeF32> ks) {
                MorphTrack mt{ name, morphHash(name), {} };
                mt.keys.assign(ks.begin(), ks.end());
                clip.morphs.push_back(std::move(mt));
            };
            addMorph("Frown", { { 0.0f, 0.55f }, { 2.2f, 0.85f }, { 3.55f, 1.0f }, { 5.8f, 0.75f }, { 9.0f, 0.55f } });
            addMorph("Snarl", { { 0.0f, 0.15f }, { 2.6f, 0.45f }, { 3.45f, 0.95f }, { 4.8f, 0.70f }, { 7.0f, 0.20f }, { 9.0f, 0.15f } });
            addMorph("Blink L", { { 0.0f, 0.0f }, { 1.40f, 0.0f }, { 1.48f, 1.0f }, { 1.62f, 0.0f }, { 6.50f, 0.0f }, { 6.58f, 1.0f }, { 6.72f, 0.0f }, { 9.0f, 0.0f } });
            addMorph("Blink R", { { 0.0f, 0.0f }, { 1.40f, 0.0f }, { 1.48f, 1.0f }, { 1.62f, 0.0f }, { 6.50f, 0.0f }, { 6.58f, 1.0f }, { 6.72f, 0.0f }, { 9.0f, 0.0f } });

            // Gameplay-style AnimEvents driving VFX & camera shake
            clip.events.push_back({ 1.65f, "charge_start", 1.0f });
            clip.events.push_back({ 2.30f, "trail_start",  1.0f });
            clip.events.push_back({ 3.55f, "staff_impact", 0.92f });
            clip.events.push_back({ 3.82f, "trail_end",    0.0f });

            return clip;
        }

        // Builds the looping 9.0-second cinematic spline camera sequence (reusing T16.4 CinematicSequence).
        CinematicSequence makeCombatCameraSequence()
        {
            CinematicSequence seq{};
            seq.duration = CombatDemo::kCycleSeconds;
            auto addKey = [&](f32 t, Vec3 pos, Vec3 look, f32 fov, f32 focusDist, f32 fStop) {
                CinematicKey k{};
                k.time          = t;
                k.position      = pos;
                k.lookAt        = look;
                k.hasLookAt     = true;
                k.fovDegrees    = fov;
                k.timeOfDay     = -1.0f; // let scene environment drive twilight
                k.focusDistance = focusDist;
                k.fStop         = fStop;
                k.focalLengthMm = 48.0f;
                k.hasDof        = true;
                seq.keys.push_back(k);
            };
            // Dramatic low hero framing around the creature & impact crater; returns cleanly to start at 9.0 s
            addKey(0.00f, { -2.25f, 1.22f, 3.65f }, { 0.08f, 1.05f, 0.15f }, 46.0f, 4.10f, 2.5f);
            addKey(2.05f, { -1.55f, 1.48f, 4.15f }, { 0.12f, 1.38f, 0.10f }, 48.0f, 4.35f, 2.8f);
            addKey(3.05f, { -0.85f, 1.82f, 4.55f }, { 0.14f, 1.42f, 0.30f }, 50.0f, 4.45f, 2.8f);
            addKey(3.75f, {  0.75f, 1.15f, 3.55f }, { 0.20f, 0.65f, 0.72f }, 47.0f, 3.15f, 2.2f);
            addKey(5.35f, {  2.35f, 1.24f, 3.25f }, { 0.18f, 0.72f, 0.58f }, 46.0f, 3.55f, 2.4f);
            addKey(7.25f, { -0.35f, 1.36f, 3.90f }, { 0.10f, 1.02f, 0.20f }, 46.0f, 3.85f, 2.5f);
            addKey(9.00f, { -2.25f, 1.22f, 3.65f }, { 0.08f, 1.05f, 0.15f }, 46.0f, 4.10f, 2.5f);
            return seq;
        }

        // Helper to decompose a rigid TRS matrix into position + unit quaternion.
        void decomposeRigid(const Mat4& m, Vec3& outPos, Quat& outRot) noexcept
        {
            outPos = m.getTranslation();
            DirectX::XMVECTOR s, r, t;
            if (DirectX::XMMatrixDecompose(&s, &r, &t, m.toXM()))
                outRot = Quat(r).normalized();
            else
                outRot = Quat::identity();
        }
    }

    void CombatDemo::reset() noexcept
    {
        m_active         = false;
        m_vfxApplied     = true;
        m_cycleTime      = 0.0f;
        m_cameraTime     = 0.0f;
        m_cycleIndex     = 0;
        m_timeScale      = 1.0f;
        m_slowMoElapsed  = -1.0f;
        m_impactAge      = -1.0f;
        m_chargeLevel    = 0.0f;
        m_charging       = false;
        m_ribbonOn       = false;
        m_impactFired    = false;
        m_creatureRoot   = ecs::kNullEntity;
        m_creatureBody   = ecs::kNullEntity;
        m_staffRoot      = ecs::kNullEntity;
        m_staffCore      = ecs::kNullEntity;
        m_staffLight     = ecs::kNullEntity;
        m_impactLight    = ecs::kNullEntity;
        m_scorchDecal    = ecs::kNullEntity;
        m_cameraEntity   = ecs::kNullEntity;
        m_ribbonEmitter  = ecs::kNullEntity;
        m_chargeEmitter  = ecs::kNullEntity;
        m_shockwaveEmitter = ecs::kNullEntity;
        m_smokeEmitter   = ecs::kNullEntity;
        m_sparksEmitter  = ecs::kNullEntity;
        m_bounceEmbers   = ecs::kNullEntity;
        m_shardsEmitter  = ecs::kNullEntity;
        m_handRBone      = -1;
    }

    void CombatDemo::load(Scene& scene, AssetDatabase& assets, bool combatVfxEnabled)
    {
        reset();
        scene.clear();
        scene.setTimeScale(1.0f);

        // 1. Register procedural meshes & materials (idempotent across reloads)
        m_staffShaftMesh = AssetDatabase::idFromPath(kStaffMesh);

        m_staffCoreMesh = AssetDatabase::idFromPath(kStaffCoreMesh);

        m_rockShardMesh = AssetDatabase::idFromPath(kRockShardMesh);
        for (const u64 id : { m_staffShaftMesh, m_staffCoreMesh, m_rockShardMesh }) (void)loadFighterAsset(assets, id);

        auto ensureMat = [&](const char* path, const MaterialAsset& def) -> u64 {
            const u64 id = AssetDatabase::idFromPath(path);
            if (auto* existing = assets.material(id)) { *existing = def; existing->id = id; existing->path = path; return id; }
            return assets.addMaterial(path, def);
        };

        MaterialAsset courtyardMat{};
        courtyardMat.name      = "Combat Courtyard Stone";
        courtyardMat.baseColor = { 0.065f, 0.072f, 0.090f };
        courtyardMat.roughness = 0.16f;
        courtyardMat.metallic  = 0.06f;
        courtyardMat.porosity  = 0.0f; // dark polished temple basalt matches wet puddle roughness seamlessly under feet/staff
        const u64 matCourtyard = ensureMat(kMatCourtyardStone, courtyardMat);

        MaterialAsset pillarMat{};
        pillarMat.name      = "Combat Pillar Stone";
        pillarMat.baseColor = { 0.24f, 0.23f, 0.25f };
        pillarMat.roughness = 0.62f;
        pillarMat.metallic  = 0.02f;
        pillarMat.porosity  = 0.55f;
        m_pillarStoneMat    = ensureMat(kMatPillarStone, pillarMat);

        MaterialAsset bronzeMat{};
        bronzeMat.name      = "Combat Staff Bronze";
        bronzeMat.baseColor = { 0.36f, 0.25f, 0.15f };
        bronzeMat.metallic  = 0.88f;
        bronzeMat.roughness = 0.26f;
        const u64 matBronze = ensureMat(kMatStaffBronze, bronzeMat);

        MaterialAsset coreMat{};
        coreMat.name              = "Combat Staff Core";
        coreMat.baseColor         = { 1.0f, 0.72f, 0.28f };
        coreMat.emissive          = { 1.0f, 0.62f, 0.16f };
        coreMat.emissiveIntensity = 4.0f;
        coreMat.roughness         = 0.12f;
        m_staffCoreMat            = ensureMat(kMatStaffCore, coreMat);

        MaterialAsset coalsMat{};
        coalsMat.name              = "Combat Brazier Coals";
        coalsMat.baseColor         = { 0.15f, 0.04f, 0.01f };
        coalsMat.emissive          = { 1.0f, 0.42f, 0.08f };
        coalsMat.emissiveIntensity = 7.5f;
        coalsMat.roughness         = 0.75f;
        const u64 matCoals         = ensureMat(kMatBrazierCoals, coalsMat);

        auto addBoxEntity = [&](const char* name, u64 meshId, u64 matId, Vec3 pos, Vec3 scale, Vec3 eulerDeg = {}, EntityId parent = ecs::kNullEntity) {
            const EntityId e = scene.createEntity(name, parent);
            auto& mr = scene.registry().emplace<MeshRendererComponent>(e);
            mr.mesh.id     = meshId;
            mr.material.id = matId;
            auto& tr = scene.transform(e);
            tr.position = pos;
            tr.scale    = scale;
            tr.rotation = Quat::fromEulerDegrees(eulerDeg);
            return e;
        };

        // 2. Environment: moonlit indigo dusk, volumetric height fog, T7.7 Rain wetness & puddles, Filmic tone curve
        const EntityId envEnt = scene.createEntity("Environment");
        auto& ec = scene.registry().emplace<EnvironmentComponent>(envEnt);
        ec.physicalSky             = true;
        ec.timeOfDayEnabled        = true;
        ec.timeOfDay               = 20.45f; // moody moonlit blue twilight
        ec.dayLengthMinutes        = 24.0f;
        ec.latitude                = 42.0f;
        ec.dayOfYear               = 185.0f;
        ec.skyLightIntensity       = 0.95f;
        ec.exposureEV              = 0.12f;
        ec.volumetricFog           = true;
        ec.heightFogDensity        = 0.0085f;
        ec.heightFogFalloff        = 0.26f;
        ec.heightFogBase           = 0.0f;
        ec.fogAlbedo               = { 0.66f, 0.76f, 0.92f };
        ec.fogAnisotropy           = 0.58f;
        ec.fogNoise                = 0.55f;
        ec.volumetricRange         = 80.0f;
        ec.volumetricClouds        = true;
        ec.cloudCoverage           = 0.48f;
        ec.cloudDensity            = 0.032f;
        ec.cirrusCoverage          = 0.35f;
        ec.weatherEnabled          = true;
        ec.weatherState            = WeatherState::Rain; // T7.7: wet ground, puddles, soft rain catching flash & sparks
        ec.weatherTransitionSeconds = 0.5f;
        ec.tonemapCurve            = TonemapCurve::Filmic;
        ec.filmicContrast          = 1.28f;
        ec.filmicShoulder          = 1.10f;
        ec.filmicHighlightDesat    = 0.55f;
        ec.vignetteIntensity       = 0.26f;
        ec.vignetteSmoothness      = 0.52f;
        ec.lensFlareIntensity      = 0.0f; // rely on clean physical bloom + Filmic rolloff without rainbow ghosts

        // Low-lying ground mist FogVolume so smoke, sparks and flash light carve rich volumetric glow
        {
            const EntityId mist = scene.createEntity("Courtyard Ground Mist");
            scene.transform(mist).position = { 0.0, 0.85, 0.5 };
            auto& fv = scene.registry().emplace<FogVolumeComponent>(mist);
            fv.shape       = FogVolumeShape::Box;
            fv.extents     = { 15.0f, 1.25f, 15.0f };
            fv.density     = 0.016f;
            fv.albedo      = { 0.64f, 0.75f, 0.92f };
            fv.falloff     = 0.45f;
            fv.noiseScale  = 4.2f;
            fv.noiseAmount = 0.62f;
            fv.enabled     = true;
        }

        // Cool directional moonlight (drives rim light + VSM shadows across wet stone and creature fur)
        {
            const EntityId moon = scene.createEntity("Moon Light");
            auto& lc = scene.registry().emplace<LightComponent>(moon);
            lc.type        = LightType::Directional;
            lc.color       = { 0.58f, 0.72f, 1.00f };
            lc.intensity   = 1.65f;
            lc.castShadows = true;
            scene.transform(moon).rotation = Quat::fromEulerDegrees({ 38.0f, 152.0f, 0.0f });
        }

        // Subtle cool overhead rim fill so the creature's dark fur and bronze staff read crisply even before impact
        {
            const EntityId rim = scene.createEntity("Arena Rim Key");
            auto& lc = scene.registry().emplace<LightComponent>(rim);
            lc.type        = LightType::Point;
            lc.color       = { 0.45f, 0.66f, 1.00f };
            lc.intensity   = 18.0f;
            lc.range       = 14.0f;
            lc.castShadows = false;
            scene.transform(rim).position = { -2.8, 3.8, -3.5 };
        }

        // 3. Wet Ancient Stone Courtyard Arena
        {
            const EntityId floor = addBoxEntity("Courtyard Floor", assets.plane, matCourtyard, { 0, 0, 0 }, { 44, 1, 44 });
            (void)floor;

            // Slight outer stone border tiles forming an octagonal ritual ring (r = 5.4 m)
            for (int i = 0; i < 8; ++i)
            {
                const f32 ang = static_cast<f32>(i) * (kTwoPi / 8.0f) + kPi / 8.0f;
                const f32 r   = 5.45f;
                const Vec3 pos{ std::sin(ang) * r, 0.09f, std::cos(ang) * r };
                addBoxEntity("Arena Curb", assets.cube, m_pillarStoneMat, pos, { 2.35f, 0.18f, 0.55f }, { 0.0f, ang * kRadToDeg, 0.0f });
            }

            // 6 dramatic weathered stone pillars in a semicircle + 4 flickering amber pillar braziers
            const f32 pillarAnglesDeg[6] = { -140.0f, -96.0f, -48.0f, 48.0f, 96.0f, 140.0f };
            for (int i = 0; i < 6; ++i)
            {
                const f32 ang = pillarAnglesDeg[i] * kDegToRad;
                const f32 r   = 7.4f;
                const Vec3 pPos{ std::sin(ang) * r, 0.0f, std::cos(ang) * r };
                const EntityId pil = scene.createEntity(std::format("Arena Pillar {}", i + 1));
                scene.transform(pil).position = pPos;
                scene.transform(pil).rotation = Quat::fromEulerDegrees({ 0.0f, pillarAnglesDeg[i], 0.0f });

                addBoxEntity("Pillar Plinth", assets.cube, m_pillarStoneMat, { 0, 0.25f, 0 }, { 1.35f, 0.50f, 1.35f }, {}, pil);
                addBoxEntity("Pillar Shaft", assets.cylinder, m_pillarStoneMat, { 0, 3.15f, 0 }, { 0.78f, 5.4f, 0.78f }, {}, pil);
                addBoxEntity("Pillar Capital", assets.cube, m_pillarStoneMat, { 0, 5.95f, 0 }, { 1.40f, 0.42f, 1.40f }, {}, pil);

                // Warm amber braziers on the 4 rear/side pillars (frame background + create rich bokeh discs)
                if (i == 0 || i == 1 || i == 4 || i == 5)
                {
                    const Vec3 inward{ -std::sin(ang) * 0.85f, 2.35f, -std::cos(ang) * 0.85f };
                    const EntityId br = scene.createEntity(std::format("Brazier {}", i + 1));
                    scene.transform(br).position = pPos + inward;
                    addBoxEntity("Brazier Bowl", assets.cylinder, matBronze, { 0, -0.10f, 0 }, { 0.48f, 0.22f, 0.48f }, {}, br);
                    addBoxEntity("Brazier Coals", assets.sphere, matCoals, { 0, 0.04f, 0 }, { 0.34f, 0.16f, 0.34f }, {}, br);

                    auto& bl = scene.registry().emplace<LightComponent>(br);
                    bl.type        = LightType::Point;
                    bl.color       = { 1.0f, 0.52f, 0.16f };
                    bl.intensity   = 15.0f;
                    bl.range       = 11.5f;
                    bl.castShadows = true;
                }
            }

            // Broken low ruins & open colonnade arch lintels framing the dark moonlit twilight sky
            addBoxEntity("Ruined Arch Left",  assets.cube, m_pillarStoneMat, { -4.4f, 0.42f, -3.2f }, { 1.45f, 0.84f, 0.95f }, { 0.0f, 24.0f, 3.0f });
            addBoxEntity("Ruined Arch Right", assets.cube, m_pillarStoneMat, {  4.6f, 0.38f, -2.6f }, { 1.30f, 0.76f, 1.05f }, { -2.0f, -31.0f, 0.0f });
            // Distant temple colonnade silhouette (open to night sky & clouds instead of a flat solid wall)
            const f32 backColX[4] = { -6.0f, -2.2f, 2.2f, 6.0f };
            for (int i = 0; i < 4; ++i)
            {
                const f32 h = (i == 1 || i == 2) ? 6.4f : 4.2f;
                addBoxEntity("Temple Column", assets.cylinder, m_pillarStoneMat, { backColX[i], h * 0.5f, -10.5f }, { 0.72f, h, 0.72f });
                addBoxEntity("Temple Plinth", assets.cube, m_pillarStoneMat, { backColX[i], 0.28f, -10.5f }, { 1.25f, 0.56f, 1.25f });
            }
            addBoxEntity("Temple Arch Lintel", assets.cube, m_pillarStoneMat, { 0.0f, 6.55f, -10.5f }, { 5.4f, 0.65f, 1.05f });
            addBoxEntity("Temple Low Step",    assets.cube, m_pillarStoneMat, { 0.0f, 0.16f, -10.5f }, { 15.0f, 0.32f, 2.2f });
        }

        // 4. Procedural Hero Creature (with 1M fur strands + simulated crimson cloth cape) + Strike Clip
        m_creatureRoot = world::spawnCreature(scene, assets, { 0.0f, 0.0f, -0.35f }, 0.0f, false, true);
        const u64 skelId = AssetDatabase::idFromPath(kCreatureSkeleton);
        const SkeletonAsset* skel = assets.skeleton(skelId);
        if (skel)
        {
            m_strikeClipId = AssetDatabase::idFromPath(kCombatStrikeClip);
            if (!assets.animClip(m_strikeClipId))
                m_strikeClipId = assets.addAnimClip(kCombatStrikeClip, makeCreatureStaffStrikeClip(*skel));
            m_handRBone = skel->findBone("HandR");
        }

        for (const EntityId child : scene.childrenOf(m_creatureRoot))
        {
            if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(child))
            {
                sk->clip.id      = m_strikeClipId;
                sk->useAnimGraph = false;
                sk->animTime     = 0.0f;
                sk->playing      = true;
                if (scene.name(child) == "Creature Body")
                {
                    m_creatureBody = child;
                    // Use the authored martial counterbalance pose on HandL (no stomach-crossing twist)
                    sk->ikEnabled = false;
                }
            }
        }

        // 5. Procedural Ornate Combat Staff (parented dynamically to HandR in postAnimUpdate)
        m_staffRoot = scene.createEntity("Combat Staff");
        addBoxEntity("Staff Shaft", m_staffShaftMesh, matBronze, { 0, 0, 0 }, { 1, 1, 1 }, {}, m_staffRoot);
        m_staffCore = addBoxEntity("Staff Finial Core", m_staffCoreMesh, m_staffCoreMat, { 0, 0, 0 }, { 1, 1, 1 }, {}, m_staffRoot);

        // Staff head dynamic glow light (budgeted by ReSTIR/clustered lighting)
        m_staffLight = scene.createEntity("Combat Staff Light", m_staffRoot);
        scene.transform(m_staffLight).position = { 0.0, 1.30, 0.0 };
        {
            auto& sl = scene.registry().emplace<LightComponent>(m_staffLight);
            sl.type        = LightType::Point;
            sl.color       = { 1.0f, 0.64f, 0.22f };
            sl.intensity   = combatVfxEnabled ? 4.5f : 0.0f;
            sl.range       = 8.5f;
            sl.castShadows = false;
        }

        // 6. Impact Flash Light (normal Point light budgeted by ReSTIR/clustered lighting, warmed up on frame 0)
        m_impactLight = scene.createEntity("Combat Impact Flash");
        scene.transform(m_impactLight).position = { m_impactPos.x, 0.85, m_impactPos.z };
        {
            auto& fl = scene.registry().emplace<LightComponent>(m_impactLight);
            fl.type        = LightType::Point;
            fl.color       = { 1.0f, 0.70f, 0.28f };
            fl.intensity   = 0.0f;
            fl.range       = 24.0f;
            fl.castShadows = true;
        }

        // 7. Scorch Mark Decal with Jagged Glowing Radial Cracks (warmed up on frame 0 with opacity 0)
        m_scorchDecal = scene.createEntity("Combat Scorch Decal");
        scene.transform(m_scorchDecal).position = { m_impactPos.x, 0.02, m_impactPos.z };
        scene.transform(m_scorchDecal).scale    = { 3.8f, 0.70f, 3.8f };
        {
            auto& dc = scene.registry().emplace<DecalComponent>(m_scorchDecal);
            dc.baseColor         = { 0.03f, 0.028f, 0.026f };
            dc.opacity           = 0.0f;
            dc.roughness         = 0.92f;
            dc.normalStrength    = 1.65f;
            dc.emissiveColor     = { 1.0f, 0.56f, 0.14f };
            dc.emissiveIntensity = 0.0f;
            dc.blendMode         = DecalBlendMode::AlphaBlend;
            dc.edgeFade          = 0.25f;
            dc.affectDynamic     = false;
            dc.bakeIntoTerrain   = false;
            dc.pattern           = DecalPattern::RadialCracks;
            dc.enabled           = combatVfxEnabled;
        }

        // 8. Combat VFX Particle Emitters (created when combatVfxEnabled so pipelines & buffers warm up on frame 0)
        m_ribbonEmitter    = scene.createEntity("Combat Staff Ribbon", m_staffRoot);
        scene.transform(m_ribbonEmitter).position = { 0.0, 1.05, 0.0 }; // midpoint of glowing head/blade span

        m_chargeEmitter    = scene.createEntity("Combat Charge Sparks", m_staffRoot);
        scene.transform(m_chargeEmitter).position = { 0.0, 1.30, 0.0 };

        m_bounceEmbers     = scene.createEntity("Combat Bounce Embers");
        scene.transform(m_bounceEmbers).position = { m_impactPos.x, 0.15, m_impactPos.z };

        m_shockwaveEmitter = scene.createEntity("Combat Shockwave Dust");
        scene.transform(m_shockwaveEmitter).position = { m_impactPos.x, 0.18, m_impactPos.z };

        m_smokeEmitter     = scene.createEntity("Combat Impact Smoke");
        scene.transform(m_smokeEmitter).position = { m_impactPos.x, 0.28, m_impactPos.z };

        m_sparksEmitter    = scene.createEntity("Combat Impact Sparks");
        scene.transform(m_sparksEmitter).position = { m_impactPos.x, 0.24, m_impactPos.z };

        m_shardsEmitter    = scene.createEntity("Combat Stone Shards");
        scene.transform(m_shardsEmitter).position = { m_impactPos.x, 0.25, m_impactPos.z };

        m_vfxApplied = !combatVfxEnabled; // force initial sync
        setVfxActive(scene, assets, combatVfxEnabled);

        // 9. Primary Camera + Reusable CameraShakeComponent
        m_cameraEntity = scene.createEntity("Combat Camera");
        {
            auto& cc = scene.registry().emplace<CameraComponent>(m_cameraEntity);
            cc.primary          = true;
            cc.fovDegrees       = 46.0f;
            cc.dofEnabled       = combatVfxEnabled;
            cc.dofFocusDistance = 4.65f;
            cc.dofFStop         = 2.6f;
            cc.dofFocalLengthMm = 48.0f;
            cc.dofBladeCount    = 6;
            cc.dofCinematic     = false; // 37-tap normal mode keeps DoF ~0.55 ms (inside 2.0 ms total budget)
            cc.dofCatsEye       = 0.22f;

            auto& sh = scene.registry().emplace<CameraShakeComponent>(m_cameraEntity);
            sh.trauma      = 0.0f;
            sh.decayRate   = 1.10f;
            sh.maxPitchDeg = 2.6f;
            sh.maxYawDeg   = 2.1f;
            sh.maxRollDeg  = 3.6f;
            sh.maxOffset   = 0.14f;
            sh.frequency   = 22.0f;
            sh.seed        = 1603u;
            sh.enabled     = combatVfxEnabled;
        }

        m_cameraSeq = makeCombatCameraSequence();
        m_active    = true;

        // Evaluate pose 0 immediately so staff & bounds are positioned before frame 0
        anim::updateSceneAnimations(scene, assets, 0.0f, false, nullptr);
        scene.updateTransforms();
        attachStaffToHand(scene, assets);
        scene.updateTransforms();
    }

    void CombatDemo::setVfxActive(Scene& scene, AssetDatabase& assets, bool enable)
    {
        if (m_vfxApplied == enable) return;
        m_vfxApplied = enable;
        auto& reg = scene.registry();

        const EntityId emitterEntities[] = {
            m_ribbonEmitter, m_chargeEmitter, m_bounceEmbers,
            m_shockwaveEmitter, m_smokeEmitter, m_sparksEmitter, m_shardsEmitter
        };

        if (!enable)
        {
            for (const EntityId e : emitterEntities)
                if (scene.isValid(e) && reg.has<ParticleEmitterComponent>(e))
                    reg.remove<ParticleEmitterComponent>(e);
            if (scene.isValid(m_scorchDecal) && reg.has<DecalComponent>(m_scorchDecal))
                reg.get<DecalComponent>(m_scorchDecal).enabled = false;
            if (scene.isValid(m_impactLight) && reg.has<LightComponent>(m_impactLight))
                reg.get<LightComponent>(m_impactLight).intensity = 0.0f;
            if (scene.isValid(m_staffLight) && reg.has<LightComponent>(m_staffLight))
                reg.get<LightComponent>(m_staffLight).intensity = 0.0f;
            if (auto* cm = assets.material(m_staffCoreMat))
                cm->emissiveIntensity = 0.5f;
            if (scene.isValid(m_cameraEntity))
            {
                if (auto* cc = reg.tryGet<CameraComponent>(m_cameraEntity)) cc->dofEnabled = false;
                if (auto* sh = reg.tryGet<CameraShakeComponent>(m_cameraEntity)) { sh->enabled = false; sh->trauma = 0.0f; }
            }
            return;
        }

        // Enable all combat VFX emitters (pre-created on frame 0 so zero hitch when impact fires!)
        auto ensureEmitter = [&](EntityId e) -> ParticleEmitterComponent& {
            if (reg.has<ParticleEmitterComponent>(e)) return reg.get<ParticleEmitterComponent>(e);
            return reg.emplace<ParticleEmitterComponent>(e);
        };

        // 1. Curved glowing staff head ribbon (T14.2 EmitterStrip: sleek fiery gold-crimson arc, no white blowout)
        {
            auto& pr = ensureEmitter(m_ribbonEmitter);
            pr = {};
            pr.maxParticles        = 256;
            pr.emissionRate        = 0.0f;
            pr.lifetimeMin         = 0.30f;
            pr.lifetimeMax         = 0.34f;
            pr.sizeStart           = 0.26f;
            pr.sizeEnd             = 0.04f;
            pr.colorStart          = { 1.00f, 0.56f, 0.12f };
            pr.colorEnd            = { 0.88f, 0.08f, 0.01f };
            pr.emissiveIntensity   = 3.4f;
            pr.additive            = true;
            pr.playing             = m_ribbonOn;
            pr.injectFog           = false;
            pr.fogDensity          = 0.0f;
            pr.ribbonMode          = ParticleRibbonMode::EmitterStrip;
            pr.ribbonBladeLength   = 0.44f;
            pr.ribbonUvScale       = 0.85f;
            pr.ribbonSegmentLength = 0.030f;
        }

        // 2. Staff charge gathering wisps/embers during wind-up
        {
            auto& pe = ensureEmitter(m_chargeEmitter);
            pe = {};
            pe.maxParticles      = 128;
            pe.emissionRate      = m_charging ? 36.0f : 0.0f;
            pe.lifetimeMin       = 0.35f;
            pe.lifetimeMax       = 0.70f;
            pe.speedMin          = 0.4f;
            pe.speedMax          = 1.4f;
            pe.spreadDegrees     = 180.0f;
            pe.gravity           = { 0.0f, 0.6f, 0.0f };
            pe.drag              = 1.4f;
            pe.curlNoiseStrength = 1.6f;
            pe.curlFrequency     = 0.8f;
            pe.vortexStrength    = 8.5f;
            pe.vortexPull        = 4.5f;
            pe.vortexRadius      = 0.75f;
            pe.sizeStart         = 0.042f;
            pe.sizeEnd           = 0.006f;
            pe.colorStart        = { 1.00f, 0.85f, 0.36f };
            pe.colorEnd          = { 1.00f, 0.28f, 0.04f };
            pe.emissiveIntensity = 7.5f;
            pe.additive          = true;
            pe.playing           = true;
            pe.shape             = EmitterShape::Sphere;
            pe.shapeRadius       = 0.26f;
            pe.injectFog         = false;
        }

        // 3. OnCollision child bounce embers (spawned via GPU event queue when sparks hit the wet floor)
        {
            auto& pe = ensureEmitter(m_bounceEmbers);
            pe = {};
            pe.maxParticles      = 512;
            pe.emissionRate      = 0.0f;
            pe.lifetimeMin       = 0.35f;
            pe.lifetimeMax       = 0.85f;
            pe.speedMin          = 1.0f;
            pe.speedMax          = 3.4f;
            pe.spreadDegrees     = 75.0f;
            pe.gravity           = { 0.0f, -8.5f, 0.0f };
            pe.drag              = 0.45f;
            pe.curlNoiseStrength = 0.6f;
            pe.sizeStart         = 0.040f;
            pe.sizeEnd           = 0.006f;
            pe.colorStart        = { 1.00f, 0.72f, 0.20f };
            pe.colorEnd          = { 0.95f, 0.12f, 0.01f };
            pe.emissiveIntensity = 6.5f;
            pe.additive          = true;
            pe.playing           = true;
            pe.shape             = EmitterShape::Point;
            pe.injectFog         = false;
        }

        // 4. Ground shockwave dust ring (fast radial outward ring of lit flipbook mist skimming the wet stone)
        {
            auto& pe = ensureEmitter(m_shockwaveEmitter);
            pe = {};
            pe.maxParticles        = 256;
            pe.emissionRate        = 0.0f;
            pe.lifetimeMin         = 0.95f;
            pe.lifetimeMax         = 1.65f;
            pe.speedMin            = 4.5f;
            pe.speedMax            = 8.6f;
            pe.spreadDegrees       = 88.0f;
            pe.gravity             = { 0.0f, 0.35f, 0.0f };
            pe.drag                = 2.15f;
            pe.curlNoiseStrength   = 1.25f;
            pe.curlFrequency       = 0.55f;
            pe.sizeStart           = 0.48f;
            pe.sizeEnd             = 1.80f;
            pe.colorStart          = { 0.56f, 0.52f, 0.50f };
            pe.colorEnd            = { 0.30f, 0.33f, 0.40f };
            pe.emissiveIntensity   = 1.0f;
            pe.additive            = false;
            pe.playing             = true;
            pe.shape               = EmitterShape::Cone;
            pe.shapeRadius         = 0.35f;
            pe.lit                 = true;
            pe.phaseG              = 0.60f;
            pe.selfShadow          = 0.90f;
            pe.opacity             = 0.84f;
            pe.injectFog           = true;
            pe.fogDensity          = 1.30f;
            pe.flipbookCols        = 8;
            pe.flipbookRows        = 8;
            pe.flipbookFps         = 0.0f;
            pe.flipbookMotionScale = 0.45f;
        }

        // 5. Volumetric lit smoke plume catching the flash & crack glow in atmospheric fog
        {
            auto& pe = ensureEmitter(m_smokeEmitter);
            pe = {};
            pe.maxParticles        = 256;
            pe.emissionRate        = 0.0f;
            pe.lifetimeMin         = 2.30f;
            pe.lifetimeMax         = 3.80f;
            pe.speedMin            = 1.4f;
            pe.speedMax            = 3.4f;
            pe.spreadDegrees       = 58.0f;
            pe.gravity             = { 0.0f, 0.85f, 0.0f };
            pe.drag                = 0.90f;
            pe.curlNoiseStrength   = 1.65f;
            pe.curlFrequency       = 0.50f;
            pe.vortexStrength      = 4.8f;
            pe.vortexPull          = 1.15f;
            pe.vortexAxis          = { 0.0f, 1.0f, 0.0f };
            pe.vortexRadius        = 2.8f;
            pe.vortexFalloff       = 1.4f;
            pe.sizeStart           = 0.46f;
            pe.sizeEnd             = 1.65f;
            pe.colorStart          = { 0.34f, 0.32f, 0.34f };
            pe.colorEnd            = { 0.18f, 0.20f, 0.24f };
            pe.emissiveIntensity   = 1.0f;
            pe.additive            = false;
            pe.playing             = true;
            pe.shape               = EmitterShape::Cone;
            pe.shapeRadius         = 0.42f;
            pe.lit                 = true;
            pe.phaseG              = 0.62f;
            pe.selfShadow          = 1.25f;
            pe.opacity             = 0.78f;
            pe.injectFog           = true;
            pe.fogDensity          = 1.65f;
            pe.flipbookCols        = 8;
            pe.flipbookRows        = 8;
            pe.flipbookFps         = 0.0f;
            pe.flipbookMotionScale = 0.48f;
        }

        // 6. Blazing impact sparks with curved trails, GPU depth collisions, GPU particle lights & OnCollision events
        {
            auto& pe = ensureEmitter(m_sparksEmitter);
            pe = {};
            pe.maxParticles         = 512;
            pe.emissionRate         = 0.0f;
            pe.lifetimeMin          = 1.25f;
            pe.lifetimeMax          = 2.45f;
            pe.speedMin             = 3.4f;
            pe.speedMax             = 8.2f;
            pe.spreadDegrees        = 68.0f;
            pe.gravity              = { 0.0f, -13.0f, 0.0f };
            pe.drag                 = 0.24f;
            pe.curlNoiseStrength    = 0.85f;
            pe.curlFrequency        = 0.65f;
            pe.sizeStart            = 0.014f;
            pe.sizeEnd              = 0.003f;
            pe.colorStart           = { 1.00f, 0.74f, 0.22f };
            pe.colorEnd             = { 1.00f, 0.18f, 0.01f };
            pe.emissiveIntensity    = 5.6f;
            pe.additive             = true;
            pe.playing              = true;
            pe.shape                = EmitterShape::Sphere;
            pe.shapeRadius          = 0.22f;
            pe.injectFog            = false;
            pe.fogDensity           = 0.0f;
            pe.ribbonMode           = ParticleRibbonMode::ParticleTrail;
            pe.ribbonUvScale        = 1.50f;
            pe.collisionEnabled     = true;
            pe.collisionBounce      = 0.54f;
            pe.collisionFriction    = 0.22f;
            pe.collisionKillChance  = 0.22f;
            pe.collisionThickness   = 0.40f;
            pe.emitLights           = true;
            pe.lightRange           = 2.6f; // crisp localized molten glow on wet floor without flooding distant clusters/fur
            pe.lightIntensity       = 0.5f;
            pe.eventTrigger         = ParticleEventTrigger::OnCollision;
            pe.eventTargetEntity    = "Combat Bounce Embers";
            pe.eventSpawnCount      = 2;
            pe.eventInheritVelocity = 0.25f;
        }

        // 7. Shattered basalt stone shards thrown up by impact & bouncing off wet floor (T14.2 mesh particles)
        {
            auto& pe = ensureEmitter(m_shardsEmitter);
            pe = {};
            pe.maxParticles       = 96;
            pe.emissionRate       = 0.0f;
            pe.lifetimeMin        = 2.2f;
            pe.lifetimeMax        = 3.6f;
            pe.speedMin           = 3.4f;
            pe.speedMax           = 7.4f;
            pe.spreadDegrees      = 58.0f;
            pe.gravity            = { 0.0f, -14.5f, 0.0f };
            pe.drag               = 0.10f;
            pe.curlNoiseStrength  = 0.08f;
            pe.sizeStart          = 0.20f;
            pe.sizeEnd            = 0.12f;
            pe.colorStart         = { 0.62f, 0.58f, 0.56f };
            pe.colorEnd           = { 0.38f, 0.39f, 0.42f };
            pe.emissiveIntensity  = 1.0f;
            pe.additive           = false;
            pe.lit                = true;
            pe.opacity            = 1.0f;
            pe.injectFog          = false;
            pe.playing            = true;
            pe.shape              = EmitterShape::Sphere;
            pe.shapeRadius        = 0.30f;
            pe.mesh               = reflect::AssetRef{ m_rockShardMesh };
            pe.material           = reflect::AssetRef{ m_pillarStoneMat };
            pe.spinSpeed          = 11.5f;
            pe.collisionEnabled   = true;
            pe.collisionBounce    = 0.46f;
            pe.collisionFriction  = 0.34f;
            pe.collisionThickness = 0.45f;
        }

        if (scene.isValid(m_scorchDecal) && reg.has<DecalComponent>(m_scorchDecal))
            reg.get<DecalComponent>(m_scorchDecal).enabled = true;
        if (scene.isValid(m_cameraEntity))
        {
            if (auto* cc = reg.tryGet<CameraComponent>(m_cameraEntity)) cc->dofEnabled = true;
            if (auto* sh = reg.tryGet<CameraShakeComponent>(m_cameraEntity)) sh->enabled = true;
        }
    }

    void CombatDemo::resetCycleState(Scene& scene, AssetDatabase& assets, bool combatVfxEnabled)
    {
        m_impactFired   = false;
        m_impactAge     = -1.0f;
        m_slowMoElapsed = -1.0f;
        m_timeScale     = 1.0f;
        m_charging      = false;
        m_ribbonOn      = false;
        m_chargeLevel   = 0.0f;
        scene.setTimeScale(1.0f);

        auto& reg = scene.registry();
        if (scene.isValid(m_ribbonEmitter) && reg.has<ParticleEmitterComponent>(m_ribbonEmitter))
            reg.get<ParticleEmitterComponent>(m_ribbonEmitter).playing = false;
        if (scene.isValid(m_chargeEmitter) && reg.has<ParticleEmitterComponent>(m_chargeEmitter))
            reg.get<ParticleEmitterComponent>(m_chargeEmitter).emissionRate = 0.0f;
        if (scene.isValid(m_smokeEmitter) && reg.has<ParticleEmitterComponent>(m_smokeEmitter))
            reg.get<ParticleEmitterComponent>(m_smokeEmitter).emissionRate = 0.0f;
        if (scene.isValid(m_scorchDecal) && reg.has<DecalComponent>(m_scorchDecal))
        {
            auto& dc = reg.get<DecalComponent>(m_scorchDecal);
            dc.opacity           = 0.0f;
            dc.emissiveIntensity = 0.0f;
        }
        if (scene.isValid(m_impactLight) && reg.has<LightComponent>(m_impactLight))
            reg.get<LightComponent>(m_impactLight).intensity = 0.0f;
        if (scene.isValid(m_staffLight) && reg.has<LightComponent>(m_staffLight))
            reg.get<LightComponent>(m_staffLight).intensity = combatVfxEnabled ? 4.5f : 0.0f;
        if (auto* cm = assets.material(m_staffCoreMat))
            cm->emissiveIntensity = combatVfxEnabled ? 4.0f : 0.5f;
    }

    void CombatDemo::triggerImpact(Scene& scene, f32 trauma)
    {
        if (m_impactFired) return;
        m_impactFired = true;
        m_impactAge   = 0.0f;

        // Place impact anchor at the staff head's exact XZ on the ground
        if (scene.isValid(m_staffRoot))
        {
            const Mat4 staffW = scene.transform(m_staffRoot).world;
            const Vec3 tipW   = staffW.transformPoint({ 0.0f, 1.32f, 0.0f });
            m_impactPos       = { tipW.x, 0.0f, tipW.z };
        }

        auto& reg = scene.registry();
        auto moveTo = [&](EntityId e, f32 y) {
            if (scene.isValid(e)) scene.transform(e).position = { m_impactPos.x, y, m_impactPos.z };
        };
        moveTo(m_impactLight, 1.25f);
        moveTo(m_scorchDecal, 0.02f);
        moveTo(m_shockwaveEmitter, 0.16f);
        moveTo(m_smokeEmitter, 0.26f);
        moveTo(m_sparksEmitter, 0.22f);
        moveTo(m_bounceEmbers, 0.12f);
        moveTo(m_shardsEmitter, 0.24f);

        if (!m_vfxApplied) return;

        // 1. Trigger brief cinematic slow-motion hit-stop (0.24x for 0.42 s real time, smooth ramp back to 1.0x)
        m_slowMoElapsed = 0.0f;

        // 2. Trigger reusable trauma-based camera shake
        world::triggerSceneCameraShake(scene, trauma);

        // 3. Fire synchronized particle bursts (shockwave dust, lit smoke, bouncing sparks, spinning rock shards)
        if (auto* pe = reg.tryGet<ParticleEmitterComponent>(m_shockwaveEmitter)) pe->pendingBurst += 68;
        if (auto* pe = reg.tryGet<ParticleEmitterComponent>(m_smokeEmitter))
        {
            pe->pendingBurst += 56;
            pe->emissionRate  = 14.0f; // lingering smoke rising from the hot crater
        }
        if (auto* pe = reg.tryGet<ParticleEmitterComponent>(m_sparksEmitter)) pe->pendingBurst += 200;
        if (auto* pe = reg.tryGet<ParticleEmitterComponent>(m_shardsEmitter)) pe->pendingBurst += 44;

        // 4. Surge impact flash light (dramatic warm gold-amber flash without clipping the whole frame white)
        if (auto* fl = reg.tryGet<LightComponent>(m_impactLight))
        {
            fl->color     = { 1.0f, 0.54f, 0.15f };
            fl->intensity = 46.0f;
            fl->range     = 22.0f;
        }

        // 5. Reveal charred scorch crater decal with glowing molten radial cracks
        if (auto* dc = reg.tryGet<DecalComponent>(m_scorchDecal))
        {
            dc->enabled           = true;
            dc->opacity           = 0.96f;
            dc->emissiveColor     = { 1.0f, 0.54f, 0.14f };
            dc->emissiveIntensity = 12.0f;
        }
    }

    void CombatDemo::attachStaffToHand(Scene& scene, const AssetDatabase& assets)
    {
        if (!scene.isValid(m_creatureBody) || !scene.isValid(m_staffRoot)) return;
        const auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(m_creatureBody);
        if (!sk || m_handRBone < 0 || static_cast<usize>(m_handRBone) >= sk->boneModelMatrices.size()) return;

        // Local socket transform from HandR bone space to staff grip (+Y along closed fist axis)
        // In creature rest pose, HandR wrist-to-fingers is along (+0.72, -0.68, +0.12), palm normal is (-0.68, -0.72, +0.08),
        // and thumb/grip cylinder axis is roughly +Z. Rotating staff +Y -> +Z (+90 deg around X) aligns shaft with closed fist.
        const Mat4 gripLocal =
            Mat4::trs({ 0.042f, -0.048f, 0.025f },
                      Quat::fromEulerDegrees({ 82.0f, -10.0f, -14.0f }),
                      { 1.0f, 1.0f, 1.0f });

        const Mat4 bodyWorld  = scene.transform(m_creatureBody).world;
        const Mat4 staffModel = gripLocal * sk->boneModelMatrices[static_cast<usize>(m_handRBone)];
        const Mat4 staffWorld = staffModel * bodyWorld;

        Vec3 pos{};
        Quat rot{};
        decomposeRigid(staffWorld, pos, rot);
        auto& st = scene.transform(m_staffRoot);
        st.position = pos;
        st.rotation = rot;
        (void)assets;
    }

    f32 CombatDemo::preAnimUpdate(Scene& scene, AssetDatabase& assets, f32 realDt,
                                  bool combatVfxEnabled, bool driveCamera,
                                  EditorCamera& outCam, render::DepthOfFieldParams& outDof, bool& outCameraCut)
    {
        if (!m_active || !scene.isValid(m_creatureBody))
        {
            m_active = false;
            return realDt;
        }

        // Sync runtime checkbox / CLI switch cleanly
        setVfxActive(scene, assets, combatVfxEnabled);

        const f32 safeRealDt = (std::max)(realDt, 0.0f);

        // 1. Slow-motion hit-stop envelope (real-time duration so it feels consistent at any framerate)
        if (combatVfxEnabled && m_slowMoElapsed >= 0.0f)
        {
            m_slowMoElapsed += safeRealDt;
            constexpr f32 kHold = 0.42f;
            constexpr f32 kRamp = 0.40f;
            if (m_slowMoElapsed < kHold)
                m_timeScale = 0.24f;
            else if (m_slowMoElapsed < kHold + kRamp)
                m_timeScale = std::lerp(0.24f, 1.0f, smoothstep(0.0f, 1.0f, (m_slowMoElapsed - kHold) / kRamp));
            else
            {
                m_timeScale     = 1.0f;
                m_slowMoElapsed = -1.0f;
            }
        }
        else
        {
            m_timeScale = 1.0f;
        }
        scene.setTimeScale(m_timeScale);
        const f32 simDt = safeRealDt * m_timeScale;

        // 2. Track animation cycle wrap
        if (const auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(m_creatureBody))
        {
            const f32 nextTime = sk->animTime + simDt;
            const u32 cycle = static_cast<u32>(nextTime / kCycleSeconds);
            m_cycleTime = std::fmod(nextTime, kCycleSeconds);
            if (cycle != m_cycleIndex)
            {
                m_cycleIndex = cycle;
                resetCycleState(scene, assets, combatVfxEnabled);
            }
        }

        // 3. Step reusable camera shake (real dt so impact jolt feels snappy even in slow-motion!)
        world::updateSceneCameraShakes(scene, safeRealDt);

        // 4. Advance T16.4 spline camera path (smoothly slowed slightly during bullet-time, synced to cycle)
        if (driveCamera && !m_cameraSeq.keys.empty())
        {
            const CinematicSample s = m_cameraSeq.sample(m_cycleTime);
            outCam.position   = s.position;
            outCam.yaw        = s.yaw;
            outCam.pitch      = s.pitch;
            outCam.fovDegrees = s.fovDegrees;
            if (m_cameraTime == 0.0f) outCameraCut = true;
            m_cameraTime += safeRealDt;

            if (scene.isValid(m_cameraEntity))
            {
                scene.transform(m_cameraEntity).position = s.position;
                if (auto* cc = scene.registry().tryGet<CameraComponent>(m_cameraEntity))
                {
                    cc->dofEnabled       = combatVfxEnabled && s.hasDof;
                    cc->dofFocusDistance = s.focusDistance;
                    cc->dofFStop         = s.fStop;
                    cc->dofFocalLengthMm = s.focalLengthMm;
                    cc->dofCinematic     = false;
                }
            }
            if (combatVfxEnabled && s.hasDof)
            {
                outDof.enabled       = true;
                outDof.focusDistance = s.focusDistance;
                outDof.fStop         = s.fStop;
                outDof.focalLengthMm = s.focalLengthMm;
                outDof.bladeCount    = 6;
                outDof.cinematic     = false;
                outDof.catsEye       = 0.22f;
            }
            else
            {
                outDof = {};
            }
        }

        // 5. Update staff charge energy glow, impact flash decay, and cooling scorch cracks
        auto& reg = scene.registry();
        if (combatVfxEnabled)
        {
            if (m_charging) m_chargeLevel = (std::min)(1.0f, m_chargeLevel + simDt * 0.85f);
            else            m_chargeLevel = (std::max)(0.0f, m_chargeLevel - simDt * 0.55f);

            const f32 coreGlow = 2.6f + m_chargeLevel * 6.5f + (m_impactAge >= 0.0f ? 9.0f * std::exp(-m_impactAge * 3.8f) : 0.0f);
            if (auto* cm = assets.material(m_staffCoreMat))
                cm->emissiveIntensity = coreGlow;
            if (auto* sl = reg.tryGet<LightComponent>(m_staffLight))
                sl->intensity = 3.0f + m_chargeLevel * 8.0f;

            if (m_impactAge >= 0.0f)
            {
                m_impactAge += simDt;

                // Impact flash decays from dramatic warm gold-amber surge into a warm crater ember glow
                if (auto* fl = reg.tryGet<LightComponent>(m_impactLight))
                {
                    const f32 flashBurst = 46.0f * std::exp(-m_impactAge * 5.8f);
                    const f32 emberPulse = 11.0f * std::exp(-m_impactAge * 0.55f) * (0.92f + 0.08f * std::sin(m_impactAge * 11.0f));
                    fl->intensity = (m_impactAge < 4.9f) ? (flashBurst + emberPulse) : 0.0f;
                    const f32 coolT = smoothstep(0.0f, 1.4f, m_impactAge);
                    fl->color = Vec3::lerp({ 1.0f, 0.56f, 0.16f }, { 1.0f, 0.26f, 0.03f }, coolT);
                }

                // Scorch decal glowing cracks cool from bright gold-orange -> molten red -> dark charred soot
                if (auto* dc = reg.tryGet<DecalComponent>(m_scorchDecal))
                {
                    const f32 cool = smoothstep(0.0f, 4.4f, m_impactAge);
                    const Vec3 cHot{ 1.0f, 0.56f, 0.16f };
                    const Vec3 cMid{ 1.0f, 0.22f, 0.025f };
                    const Vec3 cDim{ 0.55f, 0.04f, 0.005f };
                    dc->emissiveColor     = (cool < 0.45f) ? Vec3::lerp(cHot, cMid, cool / 0.45f) : Vec3::lerp(cMid, cDim, (cool - 0.45f) / 0.55f);
                    dc->emissiveIntensity = 12.0f * std::exp(-m_impactAge * 0.74f) * (1.0f - smoothstep(4.2f, 4.9f, m_impactAge));
                    // Soot stays charred on the wet stone, then fades gently right before loop restart
                    dc->opacity = 0.96f * (1.0f - smoothstep(4.6f, 5.2f, m_impactAge));
                }

                // Taper lingering crater smoke smoothly
                if (auto* sm = reg.tryGet<ParticleEmitterComponent>(m_smokeEmitter))
                    sm->emissionRate = 14.0f * (1.0f - smoothstep(0.8f, 3.2f, m_impactAge));
            }
        }

        return simDt;
    }

    void CombatDemo::postAnimUpdate(Scene& scene, AssetDatabase& assets, f32 simDt, bool combatVfxEnabled)
    {
        (void)simDt;
        if (!m_active || !scene.isValid(m_creatureBody)) return;

        // 1. Keep staff firmly anchored to HandR and update HandL Two-Bone IK target
        attachStaffToHand(scene, assets);

        // 2. Consume gameplay-style AnimEvents fired by the creature's strike clip!
        if (const auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(m_creatureBody))
        {
            for (const auto& [evName, evVal] : sk->firedEvents)
            {
                if (evName == "charge_start")
                {
                    m_charging = true;
                    if (combatVfxEnabled && scene.isValid(m_chargeEmitter))
                        if (auto* pe = scene.registry().tryGet<ParticleEmitterComponent>(m_chargeEmitter))
                            pe->emissionRate = 36.0f;
                }
                else if (evName == "trail_start")
                {
                    m_ribbonOn = true;
                    if (combatVfxEnabled && scene.isValid(m_ribbonEmitter))
                        if (auto* pe = scene.registry().tryGet<ParticleEmitterComponent>(m_ribbonEmitter))
                            pe->playing = true;
                }
                else if (evName == "staff_impact")
                {
                    m_charging = false;
                    if (combatVfxEnabled && scene.isValid(m_chargeEmitter))
                        if (auto* pe = scene.registry().tryGet<ParticleEmitterComponent>(m_chargeEmitter))
                            pe->emissionRate = 0.0f;
                    // Update staff world transform first so impact position matches staff head!
                    scene.updateTransforms();
                    triggerImpact(scene, evVal);
                }
                else if (evName == "trail_end")
                {
                    m_ribbonOn = false;
                    if (combatVfxEnabled && scene.isValid(m_ribbonEmitter))
                        if (auto* pe = scene.registry().tryGet<ParticleEmitterComponent>(m_ribbonEmitter))
                            pe->playing = false;
                }
            }
        }
    }

    std::string CombatDemo::runSelfTest()
    {
        if (const std::string shakeErr = world::checkCameraShake(); !shakeErr.empty())
            return shakeErr;

        const SkeletonAsset skel = world::makeCreatureSkeleton();
        const AnimClipAsset clip = makeCreatureStaffStrikeClip(skel);
        if (clip.events.size() < 4) return "combat strike clip missing AnimEvents";
        bool hasImpact = false;
        for (const AnimEvent& ev : clip.events)
            if (ev.name == "staff_impact") hasImpact = true;
        if (!hasImpact) return "combat strike clip missing staff_impact event";

        const CinematicSequence seq = makeCombatCameraSequence();
        const CinematicSample s0 = seq.sample(0.0f);
        const CinematicSample sEnd = seq.sample(kCycleSeconds);
        if ((s0.position - sEnd.position).length() > 1e-3f) return "combat camera sequence does not loop cleanly";
        return {};
    }
}
