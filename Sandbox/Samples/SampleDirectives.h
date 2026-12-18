#pragma once

#include <Acheron/Gameplay/GameplayFramework.h>
#include <array>
#include <string>

namespace samples
{
    // =========================================================================
    // Sample Game Modules (strictly outside AcheronCore — proves AcheronCore is
    // 100% general-purpose while individual games/samples define their own
    // avatars, rules, party systems, and custom Play Mode HUDs!)
    // =========================================================================

    // Shared sample HUD base for Action / Expedition / Survival / Arena sample games
    class ActionSampleDirectiveBase : public acheron::RealmDirective
    {
    public:
        bool onDrawGameHud(acheron::Engine& engine, acheron::ui::AcheronUI& ui, acheron::ui::Rect vp) override;
    };

    class GlacialExpeditionDirective : public ActionSampleDirectiveBase
    {
        ACH_CLASS(GlacialExpeditionDirective, RealmDirective, RealmDirective)
    public:
        GlacialExpeditionDirective() { autoPossessAvatar = true; defaultAvatarClass = "SentinelAvatar"; targetScore = 600; }
        static void reflectProperties(acheron::TypeBuilder<GlacialExpeditionDirective>& b)
        {
            b.desc("Sample game directive: third-person frozen sanctuary expedition.");
        }
        void onRealmBegin(acheron::GameplayContext& ctx) override;
    };

    class EclipseRitualDirective : public ActionSampleDirectiveBase
    {
        ACH_CLASS(EclipseRitualDirective, RealmDirective, RealmDirective)
    public:
        EclipseRitualDirective() { autoPossessAvatar = true; defaultAvatarClass = "SentinelAvatar"; targetScore = 750; }
        static void reflectProperties(acheron::TypeBuilder<EclipseRitualDirective>& b)
        {
            b.desc("Sample game directive: nocturnal asymmetric survival with skill-check generators.");
        }
        void onRealmBegin(acheron::GameplayContext& ctx) override;
    };

    class StormRoyaleDirective : public ActionSampleDirectiveBase
    {
        ACH_CLASS(StormRoyaleDirective, RealmDirective, RealmDirective)
    public:
        StormRoyaleDirective() { autoPossessAvatar = true; defaultAvatarClass = "SentinelAvatar"; targetScore = 450; }
        static void reflectProperties(acheron::TypeBuilder<StormRoyaleDirective>& b)
        {
            b.desc("Sample game directive: tactical arena with harvesting, 3D grid cover, and shrinking storm wall.");
        }
        void onRealmBegin(acheron::GameplayContext& ctx) override;
    };

    class SiberianAbyssDirective : public ActionSampleDirectiveBase
    {
        ACH_CLASS(SiberianAbyssDirective, RealmDirective, RealmDirective)
    public:
        SiberianAbyssDirective() { autoPossessAvatar = true; defaultAvatarClass = "SentinelAvatar"; targetScore = 700; }
        static void reflectProperties(acheron::TypeBuilder<SiberianAbyssDirective>& b)
        {
            b.desc("Sample game directive: photorealistic dark cavern with local shadows, refractive ice & climbing.");
        }
        void onRealmBegin(acheron::GameplayContext& ctx) override;
    };

    // =========================================================================
    // Stylized Open-World Action-RPG Sample (4-Character Party Switcher,
    // Elemental Skill [E], Elemental Burst [Q], & Custom Stylized HUD!)
    // =========================================================================
    struct PartyMemberSpec
    {
        const char* name;
        const char* element;
        acheron::Vec3 accentColor;
        acheron::Vec3 hairRoot;
        acheron::Vec3 hairTip;
        acheron::u32  badgeHex;
        acheron::i32  maxHp;
    };

    class StylizedRpgAvatar : public acheron::Avatar
    {
        ACH_CLASS(StylizedRpgAvatar, Avatar, Avatar)
    public:
        static void reflectProperties(acheron::TypeBuilder<StylizedRpgAvatar>& b)
        {
            b.desc("Sample Stylized Action-RPG Avatar with 4-member party switching and elemental abilities.")
             .prop("skillCooldown", "Elemental Skill CD (s)", &StylizedRpgAvatar::skillCooldown, 1.0f, 15.0f, 0.5f)
             .prop("burstCooldown", "Elemental Burst CD (s)", &StylizedRpgAvatar::burstCooldown, 2.0f, 20.0f, 0.5f);
        }

        void onSpawn(acheron::GameplayContext& ctx) override;
        void onTick(acheron::GameplayContext& ctx, acheron::f32 dt) override;

        void switchPartyMember(acheron::GameplayContext& ctx, acheron::i32 index);
        [[nodiscard]] acheron::i32 activeMemberIndex() const noexcept { return m_activeMember; }
        [[nodiscard]] acheron::f32 skillTimer() const noexcept { return m_skillTimer; }
        [[nodiscard]] acheron::f32 burstTimer() const noexcept { return m_burstTimer; }
        static const std::array<PartyMemberSpec, 4>& partyRoster() noexcept;

        acheron::f32 skillCooldown{ 4.5f };
        acheron::f32 burstCooldown{ 8.0f };

    private:
        acheron::i32 m_activeMember{ 0 };
        acheron::f32 m_skillTimer{ 0.0f };
        acheron::f32 m_burstTimer{ 0.0f };
    };

    class SakuraOverlookDirective : public acheron::RealmDirective
    {
        ACH_CLASS(SakuraOverlookDirective, RealmDirective, RealmDirective)
    public:
        SakuraOverlookDirective() { autoPossessAvatar = true; defaultAvatarClass = "StylizedRpgAvatar"; targetScore = 0; }
        static void reflectProperties(acheron::TypeBuilder<SakuraOverlookDirective>& b)
        {
            b.desc("Sample game directive: stylized painterly open-world overlook with custom RPG party HUD.");
        }
        void onRealmBegin(acheron::GameplayContext& ctx) override;
        bool onDrawGameHud(acheron::Engine& engine, acheron::ui::AcheronUI& ui, acheron::ui::Rect vp) override;
    };
}
