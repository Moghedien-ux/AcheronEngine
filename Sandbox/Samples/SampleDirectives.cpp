#include "SampleDirectives.h"
#include <Acheron/Application/Engine.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/UI/AcheronUI.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace samples
{
    using namespace acheron;

    ACH_REGISTER_CLASS(GlacialExpeditionDirective, RealmDirective, RealmDirective)
    ACH_REGISTER_CLASS(EclipseRitualDirective,     RealmDirective, RealmDirective)
    ACH_REGISTER_CLASS(StormRoyaleDirective,       RealmDirective, RealmDirective)
    ACH_REGISTER_CLASS(SiberianAbyssDirective,     RealmDirective, RealmDirective)
    ACH_REGISTER_CLASS(StylizedRpgAvatar,          Avatar,         Avatar)
    ACH_REGISTER_CLASS(SakuraOverlookDirective,    RealmDirective, RealmDirective)

    // =========================================================================
    // Action / Expedition / Horror / Arena Sample HUD (Sample-Owned — NOT Core!)
    // =========================================================================
    bool ActionSampleDirectiveBase::onDrawGameHud(Engine& engine, ui::AcheronUI& ui, ui::Rect vp)
    {
        using namespace ui;

        const std::string obj = !m_hud.objectiveText.empty() ? m_hud.objectiveText : "Explore the Realm";
        const f32 desiredW = (std::max)(480.0f, ui.fonts().measureText(FontId::Small, obj).x + 44.0f);
        const f32 cardW = std::clamp(desiredW, 460.0f, (std::max)(460.0f, vp.w - 32.0f));
        const Rect topCard{ vp.x + (vp.w - cardW) * 0.5f, vp.y + 12.0f, cardW, 56.0f };
        ui.drawRect(topCard, Theme::bgPanel.withAlpha(0.86f), 8.0f, Theme::accentEmerald.withAlpha(0.75f), 1.0f, 10.0f);

        char titleBuf[160];
        std::snprintf(titleBuf, sizeof(titleBuf), "%s  |  SCORE: %d",
            !m_hud.directiveTitle.empty() ? m_hud.directiveTitle.c_str() : "PLAY MODE", m_hud.score);
        ui.drawTextAligned({ topCard.x + 12.0f, topCard.y + 6.0f, topCard.w - 24.0f, 22.0f },
            titleBuf, FontId::Bold, Theme::accentCyan, TextAlign::Center, 0.0f);

        ui.pushClipRect(topCard.inset(8.0f, 4.0f));
        ui.drawTextAligned({ topCard.x + 12.0f, topCard.y + 30.0f, topCard.w - 24.0f, 20.0f },
            obj, FontId::Small, Theme::textSecondary, TextAlign::Center, 0.0f);
        ui.popClipRect();

        if (m_hud.bannerTimer > 0.0f && !m_hud.bannerText.empty())
        {
            const f32 txtW = ui.fonts().measureText(FontId::Bold, m_hud.bannerText).x;
            const f32 bw = std::clamp(txtW + 44.0f, 340.0f, (std::max)(340.0f, vp.w - 40.0f));
            const Rect banR{ vp.x + (vp.w - bw) * 0.5f, topCard.bottom() + 10.0f, bw, 34.0f };
            ui.drawRect(banR, Theme::accentAmberDk.withAlpha(0.92f), 7.0f, Theme::accentAmber, 1.5f, 10.0f);
            ui.drawTextAligned(banR, m_hud.bannerText, FontId::Bold, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
        }

        const ecs::EntityId playerId = engine.scene().findPrimaryAvatar();
        if (playerId.isValid())
        {
            const auto& reg   = engine.scene().registry();
            const auto* pTr   = reg.tryGet<ecs::TransformComponent>(playerId);
            const auto* stats = reg.tryGet<ecs::CombatStatsComponent>(playerId);
            const auto* inv   = reg.tryGet<ecs::InventoryComponent>(playerId);
            const auto* wpn   = reg.tryGet<ecs::WeaponLoadoutComponent>(playerId);
            const Avatar* avatar = nullptr;
            if (const auto* vc = reg.tryGet<ecs::VesselComponent>(playerId); vc && vc->instance)
                avatar = dynamic_cast<const Avatar*>(vc->instance.get());

            u32 objTotal = 0, objDone = 0;
            const ecs::ObjectiveComponent* workingObj = nullptr;
            reg.each<ecs::ObjectiveComponent>([&](ecs::EntityId, const ecs::ObjectiveComponent& o) {
                ++objTotal;
                if (o.completed) ++objDone;
                if (o.playerWorking) workingObj = &o;
            });

            const f32 hunterDist = engine.scene().nearestHunterDistance();
            const f32 terrorVal  = engine.scene().terrorPulse();
            if (objTotal > 0 || hunterDist < 18.0f)
            {
                const f32 cardH = (objTotal > 0 && hunterDist < 18.0f) ? 60.0f : 34.0f;
                const Rect hCard{ vp.x + 16.0f, vp.y + 14.0f, 224.0f, cardH };
                const Color bCol = (hunterDist < 18.0f)
                    ? Color::lerp(Theme::accentAmber, Theme::accentCrimson, std::clamp(terrorVal, 0.0f, 1.0f))
                    : Theme::accentCyan;
                ui.drawRect(hCard, Theme::bgPanel.withAlpha(0.86f), 7.0f, bCol, 1.3f, 8.0f);
                f32 hy = hCard.y + 7.0f;
                if (objTotal > 0)
                {
                    char gBuf[64];
                    std::snprintf(gBuf, sizeof(gBuf), "GENERATORS:  %u / %u", objDone, objTotal);
                    ui.drawTextAligned({ hCard.x + 10.0f, hy, hCard.w - 20.0f, 20.0f },
                        gBuf, FontId::Bold, (objDone == objTotal) ? Theme::accentEmerald : Theme::accentAmber, TextAlign::Center, 0.0f);
                    hy += 24.0f;
                }
                if (hunterDist < 18.0f)
                {
                    char tBuf[64];
                    std::snprintf(tBuf, sizeof(tBuf), "TERROR RADIUS: %.1fm", hunterDist);
                    ui.drawTextAligned({ hCard.x + 10.0f, hy, hCard.w - 20.0f, 20.0f },
                        tBuf, FontId::Bold, Theme::accentCrimson, TextAlign::Center, 0.0f);
                }
            }

            if (pTr && vp.w > 780.0f)
            {
                constexpr f32 kMapSz = 148.0f;
                constexpr f32 kMapRange = 28.0f;
                const Rect mapR{ vp.right() - kMapSz - 16.0f, vp.y + 14.0f, kMapSz, kMapSz };
                ui.drawRect(mapR, Theme::bgPanelDeep.withAlpha(0.88f), 8.0f, Theme::accentCyan.withAlpha(0.75f), 1.2f, 10.0f);
                const Vec2 mc = mapR.center();
                const f32 halfSz = kMapSz * 0.5f - 6.0f;
                const f32 pxPerMeter = halfSz / kMapRange;

                ui.drawLine({ mapR.x + 6.0f, mc.y }, { mapR.right() - 6.0f, mc.y }, 1.0f, Theme::borderSubtle.withAlpha(0.55f));
                ui.drawLine({ mc.x, mapR.y + 6.0f }, { mc.x, mapR.bottom() - 6.0f }, 1.0f, Theme::borderSubtle.withAlpha(0.55f));
                ui.drawCircle(mc, halfSz * 0.50f, Theme::transparent, Theme::borderSubtle.withAlpha(0.50f), 1.0f);
                ui.drawCircle(mc, halfSz * 0.94f, Theme::transparent, Theme::borderSubtle.withAlpha(0.45f), 1.0f);

                auto worldToMap = [&](const Vec3& wp) -> Vec2 {
                    const f32 dx = (wp.x - pTr->worldPosition.x) * pxPerMeter;
                    const f32 dz = (wp.z - pTr->worldPosition.z) * pxPerMeter;
                    return {
                        std::clamp(mc.x + dx, mapR.x + 6.0f, mapR.right() - 6.0f),
                        std::clamp(mc.y - dz, mapR.y + 6.0f, mapR.bottom() - 6.0f)
                    };
                };

                const auto& sz = engine.scene().stormZone();
                if (sz.active)
                {
                    const Vec2 sc{
                        mc.x + (sz.center.x - pTr->worldPosition.x) * pxPerMeter,
                        mc.y - (sz.center.z - pTr->worldPosition.z) * pxPerMeter
                    };
                    ui.pushClipRect(mapR.inset(3.0f, 3.0f));
                    ui.drawCircle(sc, sz.currentRadius * pxPerMeter, Theme::transparent, Theme::accentViolet, 2.0f);
                    ui.popClipRect();
                }

                reg.each<ecs::TransformComponent, ecs::ObjectiveComponent>(
                    [&](ecs::EntityId, const auto& otr, const auto& o) {
                        ui.drawCircle(worldToMap(otr.worldPosition), 4.0f, o.completed ? Theme::accentEmerald : Theme::accentAmber, Theme::transparent, 0.0f, 2.0f);
                    });
                reg.each<ecs::TransformComponent, ecs::NavAgentComponent>(
                    [&](ecs::EntityId e, const auto& ntr, const auto& nav) {
                        if (!nav.hostileToAvatar) return;
                        if (const auto* cs = reg.tryGet<ecs::CombatStatsComponent>(e); cs && !cs->isAlive()) return;
                        ui.drawCircle(worldToMap(ntr.worldPosition), 4.0f, Theme::accentCrimson, Color::hex(0xFFFFFF), 1.0f, 3.0f);
                    });

                const f32 yaw = avatar ? avatar->viewYaw() : 0.0f;
                const Vec2 fwd2{ std::sin(yaw) * 10.0f, -std::cos(yaw) * 10.0f };
                ui.drawLine(mc, { mc.x + fwd2.x, mc.y + fwd2.y }, 2.2f, Theme::accentCyan);
                ui.drawCircle(mc, 3.6f, Theme::accentCyan, Color::hex(0xFFFFFF), 1.2f, 2.0f);
                ui.drawTextAligned({ mapR.x, mapR.y + 3.0f, mapR.w, 14.0f }, "N", FontId::Small, Theme::textSecondary, TextAlign::Center, 0.0f);

                if (sz.active)
                {
                    char sb[48];
                    std::snprintf(sb, sizeof(sb), "STORM P%u: %.0fm", sz.phase, sz.currentRadius);
                    ui.drawRect({ mapR.x + 8.0f, mapR.bottom() - 20.0f, mapR.w - 16.0f, 16.0f },
                        Theme::accentViolet.withAlpha(0.32f), 4.0f, Theme::accentViolet, 1.0f);
                    ui.drawTextAligned({ mapR.x + 8.0f, mapR.bottom() - 20.0f, mapR.w - 16.0f, 16.0f },
                        sb, FontId::Small, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
                }
            }

            if (workingObj)
            {
                const Vec2 c{ vp.center().x, vp.center().y + 34.0f };
                const Rect repR{ c.x - 130.0f, c.y + 66.0f, 260.0f, 22.0f };
                char rBuf[64];
                std::snprintf(rBuf, sizeof(rBuf), "REPAIRING  %.0f%%", workingObj->progress * 100.0f);
                ui.drawProgressBar(repR, workingObj->progress, rBuf, Theme::accentAmber);

                if (workingObj->skillCheckActive)
                {
                    constexpr f32 kRad = 48.0f;
                    ui.drawCircle(c, kRad + 8.0f, Theme::bgPanelDeep.withAlpha(0.84f), Theme::borderStrong, 1.5f, 10.0f);
                    ui.drawCircle(c, kRad, Theme::transparent, Theme::textMuted.withAlpha(0.55f), 4.0f);
                    auto drawArc = [&](f32 t0, f32 t1, f32 thick, Color col) {
                        constexpr int kSteps = 14;
                        for (int k = 0; k < kSteps; ++k)
                        {
                            const f32 a0 = (t0 + (t1 - t0) * (static_cast<f32>(k) / kSteps)) * kTwoPi - kHalfPi;
                            const f32 a1 = (t0 + (t1 - t0) * (static_cast<f32>(k + 1) / kSteps)) * kTwoPi - kHalfPi;
                            ui.drawLine({ c.x + std::cos(a0) * kRad, c.y + std::sin(a0) * kRad },
                                        { c.x + std::cos(a1) * kRad, c.y + std::sin(a1) * kRad }, thick, col);
                        }
                    };
                    drawArc(workingObj->skillCheckZoneStart, workingObj->skillCheckZoneEnd,  5.5f, Theme::accentAmber);
                    drawArc(workingObj->skillCheckZoneStart, workingObj->skillCheckGreatEnd, 7.0f, Color::hex(0xFFFFFF));
                    const f32 nAng = workingObj->skillCheckAngle * kTwoPi - kHalfPi;
                    ui.drawLine(c, { c.x + std::cos(nAng) * (kRad + 6.0f), c.y + std::sin(nAng) * (kRad + 6.0f) }, 3.0f, Theme::accentCrimson);
                    ui.drawCircle(c, 5.0f, Color::hex(0xFFFFFF), Theme::accentCrimson, 1.5f);
                    ui.drawTextAligned({ c.x - 42.0f, c.y - 10.0f, 84.0f, 20.0f }, "[SPACE]", FontId::Bold, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
                }
            }

            if (stats)
            {
                const Rect vitalsR{ vp.x + 18.0f, vp.bottom() - 106.0f, 236.0f, 62.0f };
                ui.drawRect(vitalsR, Theme::bgPanel.withAlpha(0.86f), 7.0f, Theme::borderStrong, 1.0f, 8.0f);
                const f32 hpFrac = std::clamp(stats->hp / (std::max)(1.0f, stats->maxHp), 0.0f, 1.0f);
                const f32 stFrac = std::clamp(stats->stamina / (std::max)(1.0f, stats->maxStamina), 0.0f, 1.0f);
                const Rect hpBg{ vitalsR.x + 10.0f, vitalsR.y + 11.0f, vitalsR.w - 20.0f, 16.0f };
                ui.drawRect(hpBg, Theme::bgPanelDeep, 4.0f, Theme::borderSubtle, 1.0f);
                if (hpFrac > 0.005f)
                    ui.drawRect({ hpBg.x + 1.0f, hpBg.y + 1.0f, (hpBg.w - 2.0f) * hpFrac, hpBg.h - 2.0f }, Theme::accentCrimson, 3.0f);
                char hpBuf[48]; std::snprintf(hpBuf, sizeof(hpBuf), "HP  %.0f / %.0f", stats->hp, stats->maxHp);
                ui.drawTextAligned(hpBg, hpBuf, FontId::Small, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
                const Rect stBg{ vitalsR.x + 10.0f, vitalsR.y + 34.0f, vitalsR.w - 20.0f, 14.0f };
                ui.drawRect(stBg, Theme::bgPanelDeep, 4.0f, Theme::borderSubtle, 1.0f);
                if (stFrac > 0.005f)
                    ui.drawRect({ stBg.x + 1.0f, stBg.y + 1.0f, (stBg.w - 2.0f) * stFrac, stBg.h - 2.0f }, Theme::accentCyan, 3.0f);
                char stBuf[48]; std::snprintf(stBuf, sizeof(stBuf), "STAMINA  %.0f%%", stFrac * 100.0f);
                ui.drawTextAligned(stBg, stBuf, FontId::Small, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
            }

            if (wpn && vp.w > 980.0f)
            {
                constexpr f32 kHotW = 452.0f;
                const Rect hotR{ vp.x + (vp.w - kHotW) * 0.5f, vp.bottom() - 106.0f, kHotW, 62.0f };
                ui.drawRect(hotR, Theme::bgPanel.withAlpha(0.88f), 7.0f,
                    wpn->buildMode ? Theme::accentCyan : Theme::borderStrong, wpn->buildMode ? 1.5f : 1.0f, 8.0f);
                const f32 slotW = 86.0f;
                f32 sx = hotR.x + 8.0f;
                const f32 sy = hotR.y + 8.0f;

                if (wpn->buildMode)
                {
                    static constexpr const char* kBldLbl[4] = { "[1] Wall", "[2] Floor", "[3] Ramp", "[4] Roof" };
                    for (int i = 0; i < 4; ++i)
                    {
                        const bool act = (wpn->buildPieceKind == static_cast<u8>(i));
                        const Rect sr{ sx, sy, slotW, 46.0f };
                        ui.drawRect(sr, act ? Theme::accentCyanDk.withAlpha(0.55f) : Theme::bgPanelDeep, 5.0f,
                            act ? Theme::accentCyan : Theme::borderSubtle, act ? 1.5f : 1.0f);
                        ui.drawTextAligned({ sr.x, sr.y + 5.0f, sr.w, 18.0f }, kBldLbl[i], FontId::Bold,
                            act ? Color::hex(0xFFFFFF) : Theme::textSecondary, TextAlign::Center, 0.0f);
                        ui.drawTextAligned({ sr.x, sr.y + 24.0f, sr.w, 16.0f }, (i == 3) ? "2 Stone" : "2 Wood",
                            FontId::Small, Theme::accentAmber, TextAlign::Center, 0.0f);
                        sx += slotW + 5.0f;
                    }
                }
                else
                {
                    char wSub[4][24];
                    std::snprintf(wSub[0], sizeof(wSub[0]), "Harvest");
                    std::snprintf(wSub[1], sizeof(wSub[1]), "Ammo %d", wpn->rifleAmmo);
                    std::snprintf(wSub[2], sizeof(wSub[2]), "Shell %d", wpn->shotgunAmmo);
                    std::snprintf(wSub[3], sizeof(wSub[3]), "Arrow %d", inv ? inv->countOf("Arrows") : 0);
                    static constexpr const char* kWpnLbl[4] = { "[1] Pickaxe", "[2] Rifle", "[3] Shotgun", "[4] Bow" };
                    for (int i = 0; i < 4; ++i)
                    {
                        const bool act = static_cast<int>(wpn->activeWeapon) == i;
                        const Rect sr{ sx, sy, slotW, 46.0f };
                        ui.drawRect(sr, act ? Theme::accentAmberDk.withAlpha(0.52f) : Theme::bgPanelDeep, 5.0f,
                            act ? Theme::accentAmber : Theme::borderSubtle, act ? 1.5f : 1.0f);
                        ui.drawTextAligned({ sr.x, sr.y + 5.0f, sr.w, 18.0f }, kWpnLbl[i], FontId::Bold,
                            act ? Color::hex(0xFFFFFF) : Theme::textSecondary, TextAlign::Center, 0.0f);
                        ui.drawTextAligned({ sr.x, sr.y + 24.0f, sr.w, 16.0f }, wSub[i],
                            FontId::Small, act ? Theme::accentCyan : Theme::textMuted, TextAlign::Center, 0.0f);
                        sx += slotW + 5.0f;
                    }
                }
                const Rect bChip{ sx, sy, 76.0f, 21.0f };
                ui.drawRect(bChip, wpn->buildMode ? Theme::accentCyan.withAlpha(0.32f) : Theme::bgPanelDeep, 4.0f,
                    wpn->buildMode ? Theme::accentCyan : Theme::borderSubtle, 1.0f);
                ui.drawTextAligned(bChip, "[B] Build", FontId::Small, wpn->buildMode ? Theme::accentCyan : Theme::textSecondary, TextAlign::Center, 0.0f);

                const Rect lChip{ sx, sy + 25.0f, 76.0f, 21.0f };
                ui.drawRect(lChip, wpn->flashlightOn ? Theme::accentAmber.withAlpha(0.32f) : Theme::bgPanelDeep, 4.0f,
                    wpn->flashlightOn ? Theme::accentAmber : Theme::borderSubtle, 1.0f);
                ui.drawTextAligned(lChip, wpn->flashlightOn ? "[L] Beam ON" : "[L] Beam", FontId::Small,
                    wpn->flashlightOn ? Theme::accentAmber : Theme::textSecondary, TextAlign::Center, 0.0f);
            }

            if (inv)
            {
                const Rect invR{ vp.right() - 322.0f, vp.bottom() - 106.0f, 304.0f, 62.0f };
                ui.drawRect(invR, Theme::bgPanel.withAlpha(0.86f), 7.0f, Theme::accentCyan.withAlpha(0.65f), 1.0f, 8.0f);
                char invLine1[96], invLine2[96];
                std::snprintf(invLine1, sizeof(invLine1), "WOOD: %d  |  STONE: %d  |  ARROWS: %d",
                    inv->countOf("Wood"), inv->countOf("Stone"), inv->countOf("Arrows"));
                std::snprintf(invLine2, sizeof(invLine2), "MEDKITS: %d [H]  |  RELICS: %d  |  SAVE [F6]",
                    inv->countOf("Medkit"), inv->countOf("Relic"));
                ui.drawTextAligned({ invR.x + 12.0f, invR.y + 8.0f, invR.w - 24.0f, 20.0f }, invLine1, FontId::Bold, Theme::accentAmber, TextAlign::Center, 0.0f);
                ui.drawTextAligned({ invR.x + 12.0f, invR.y + 32.0f, invR.w - 24.0f, 20.0f }, invLine2, FontId::Small, Theme::textSecondary, TextAlign::Center, 0.0f);
            }

            const bool showFirearmReticle = wpn && !wpn->buildMode &&
                (wpn->activeWeapon == ecs::WeaponKind::AssaultRifle || wpn->activeWeapon == ecs::WeaponKind::Shotgun);
            if ((avatar && avatar->isAiming()) || showFirearmReticle)
            {
                const Vec2 c = vp.center();
                const Color rCol = (avatar && avatar->isAiming()) ? Theme::accentCyan : Theme::accentAmber.withAlpha(0.85f);
                const f32 gap = (wpn && wpn->activeWeapon == ecs::WeaponKind::Shotgun) ? 8.0f : 5.0f;
                ui.drawLine({ c.x - gap - 9.0f, c.y }, { c.x - gap, c.y }, 2.0f, rCol);
                ui.drawLine({ c.x + gap, c.y }, { c.x + gap + 9.0f, c.y }, 2.0f, rCol);
                ui.drawLine({ c.x, c.y - gap - 9.0f }, { c.x, c.y - gap }, 2.0f, rCol);
                ui.drawLine({ c.x, c.y + gap }, { c.x, c.y + gap + 9.0f }, 2.0f, rCol);
                ui.drawCircle(c, 2.0f, Theme::accentAmber, Theme::transparent, 0.0f, 2.0f);
            }

            if (avatar && avatar->hasNearbyInteractable())
            {
                const std::string& prompt = avatar->activeInteractPrompt();
                const f32 pw = std::clamp(ui.fonts().measureText(FontId::Bold, prompt).x + 40.0f, 220.0f, 460.0f);
                const Rect pRect{ vp.x + (vp.w - pw) * 0.5f, vp.bottom() - 150.0f, pw, 34.0f };
                ui.drawRect(pRect, Theme::bgPanel.withAlpha(0.92f), 8.0f, Theme::accentAmber, 1.5f, 10.0f);
                ui.drawTextAligned(pRect, prompt, FontId::Bold, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
            }
        }

        const f32 barW = (std::min)(860.0f, vp.w - 32.0f);
        const Rect ctrlR{ vp.x + (vp.w - barW) * 0.5f, vp.bottom() - 34.0f, barW, 24.0f };
        ui.drawRect(ctrlR, Theme::bgPanelDeep.withAlpha(0.84f), 6.0f, Theme::borderStrong, 1.0f);
        ui.drawTextAligned(ctrlR,
            "WASD Move | 1-4 Weapons | Q+LMB Bow/Rope-Arrow | L Flashlight | E Climb/Grapple/Interact | Space Jump/Swim/QTE | C Dive | ESC Stop",
            FontId::Small, Theme::textSecondary, TextAlign::Center, 0.0f);
        return true;
    }

    void GlacialExpeditionDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Glacial Tomb Expedition";
        m_hud.objectiveText  = "WASD: Move | Q+LMB: Bow | 1-4: Weapons | E: Grapple/Interact | B: Build | L: Flashlight | F6/F9: Save/Load";
        postBanner("GLACIAL TOMB OF ACHERON — Unseal the Ancient Sanctuary!", 4.0f);
    }

    void EclipseRitualDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Eclipse Ritual Survival";
        m_hud.objectiveText  = "[Hold E] Repair 3 Ritual Generators | [Space] Hit Skill-Checks & Vault | [E] Drop Barricades | [L] Flashlight";
        postBanner("ECLIPSE RITUAL GROUNDS — Repair 3 Generators & Evade the Hunter!", 4.2f);
    }

    void StormRoyaleDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Aether Storm Arena";
        m_hud.objectiveText  = "[1-4] Pickaxe/Rifle/Shotgun/Bow | [B] Grid Build (1-4, R Rotate, LMB Place) | Stay inside the Storm Zone!";
        postBanner("AETHER STORM ARENA — Harvest, Build Cover & Outlast the Storm!", 4.2f);
    }

    void SiberianAbyssDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Siberian Abyss Cavern";
        m_hud.objectiveText  = "[L] Flashlight | [E] Climb Crag Wall / Grapple | [Q+LMB] Rope-Arrow Tether | [Space/C] Swim & Dive | [F] Combat";
        postBanner("SIBERIAN ABYSS CAVERN — Local Shadow Campfires, Refractive Ice & GPU Strand Hair!", 4.5f);
    }

    // =========================================================================
    // Stylized Open-World Action-RPG Sample Avatar & Custom Sample HUD
    // (100% external sample built purely on AcheronCore's general APIs!)
    // =========================================================================
    const std::array<PartyMemberSpec, 4>& StylizedRpgAvatar::partyRoster() noexcept
    {
        static const std::array<PartyMemberSpec, 4> kRoster = {{
            { "Solaria", "Solar",  { 1.00f, 0.56f, 0.28f }, { 0.72f, 0.14f, 0.05f }, { 1.00f, 0.76f, 0.16f }, 0xF97316u, 17571 },
            { "Kael",    "Storm",  { 0.78f, 0.45f, 1.00f }, { 0.24f, 0.10f, 0.46f }, { 0.78f, 0.48f, 1.00f }, 0xA855F7u, 15420 },
            { "Lyra",    "Tide",   { 0.36f, 0.78f, 1.00f }, { 0.10f, 0.26f, 0.62f }, { 0.45f, 0.88f, 1.00f }, 0x38BDF8u, 18940 },
            { "Zephyr",  "Gale",   { 0.32f, 0.96f, 0.72f }, { 0.08f, 0.36f, 0.26f }, { 0.48f, 1.00f, 0.80f }, 0x10B981u, 16180 }
        }};
        return kRoster;
    }

    void StylizedRpgAvatar::onSpawn(GameplayContext& ctx)
    {
        enableSampleActionKit = false; // Pure RPG controls — zero forced guns/pickaxes/fort-building!
        Avatar::onSpawn(ctx);
        cameraDistance = 5.8f;
        cameraHeight   = 1.68f;
        m_camYaw       = 0.0f;   // Camera looks from -Z toward +Z (sakura tree, stairs & cavern overlook!)
        m_camPitch     = -0.05f;
        m_facingYaw    = kPi;    // Hero faces camera on spawn; turns smoothly with WASD movement!
        m_activeMember = 0;
        m_skillTimer   = 0.0f;
        m_burstTimer   = 0.0f;
        // Apply initial party styling silently (no spawn burst VFX)
        const auto& spec = partyRoster()[0];
        if (ctx.scene)
        {
            if (auto* hs = ctx.scene->registry().tryGet<ecs::HairStrandComponent>(m_entity))
            {
                hs->rootColor = spec.hairRoot;
                hs->tipColor  = spec.hairTip;
            }
            if (auto* mr = ctx.scene->registry().tryGet<ecs::MeshRendererComponent>(m_entity))
            {
                mr->colorTint = { 1.0f, 1.0f, 1.0f, 1.0f };
            }
        }
    }

    void StylizedRpgAvatar::switchPartyMember(GameplayContext& ctx, i32 index)
    {
        m_activeMember = std::clamp(index, 0, 3);
        const auto& spec = partyRoster()[static_cast<usize>(m_activeMember)];
        if (ctx.scene)
        {
            if (auto* hs = ctx.scene->registry().tryGet<ecs::HairStrandComponent>(m_entity))
            {
                hs->rootColor = spec.hairRoot;
                hs->tipColor  = spec.hairTip;
            }
            if (auto* mr = ctx.scene->registry().tryGet<ecs::MeshRendererComponent>(m_entity))
            {
                mr->colorTint = Vec4(Vec3::lerp({ 1.0f, 1.0f, 1.0f }, spec.accentColor, 0.32f), 1.0f);
            }
            if (const auto* tr = getTransform(ctx))
            {
                EmberVFXSystem::triggerWorldBurst(*ctx.scene, tr->worldPosition + Vec3{ 0.0f, 1.15f, 0.0f }, EmberPreset::ArcaneSparks, 22);
            }
        }
        if (ctx.audio) ctx.audio->playEffect(SoundEffect::RelicChime, 0.55f, 1.05f + 0.08f * static_cast<f32>(m_activeMember));
    }

    void StylizedRpgAvatar::onTick(GameplayContext& ctx, f32 dt)
    {
        Avatar::onTick(ctx, dt);
        m_skillTimer = (std::max)(0.0f, m_skillTimer - dt);
        m_burstTimer = (std::max)(0.0f, m_burstTimer - dt);

        if (ctx.input && !ctx.inputCapturedByUi)
        {
            if (ctx.input->isKeyPressed('1')) switchPartyMember(ctx, 0);
            if (ctx.input->isKeyPressed('2')) switchPartyMember(ctx, 1);
            if (ctx.input->isKeyPressed('3')) switchPartyMember(ctx, 2);
            if (ctx.input->isKeyPressed('4')) switchPartyMember(ctx, 3);

            if (ctx.input->isKeyPressed('E') && m_skillTimer <= 0.0f && ctx.scene)
            {
                m_skillTimer = skillCooldown;
                if (const auto* tr = getTransform(ctx))
                {
                    EmberVFXSystem::triggerWorldBurst(*ctx.scene, tr->worldPosition + Vec3{ 0.0f, 1.2f, 0.0f }, EmberPreset::Campfire, 36);
                    if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::SwordSlash, tr->position, 0.72f, 26.0f, 1.15f);
                }
                if (auto* anim = ctx.scene->registry().tryGet<ecs::AnimatorComponent>(m_entity))
                {
                    anim->stateMachine.attackTimer = 0.55f;
                    anim->playClip("Attack", 0.06f);
                }
                addCameraTrauma(0.18f);
            }
            if (ctx.input->isKeyPressed('Q') && m_burstTimer <= 0.0f && ctx.scene)
            {
                m_burstTimer = burstCooldown;
                if (const auto* tr = getTransform(ctx))
                {
                    EmberVFXSystem::triggerWorldBurst(*ctx.scene, tr->worldPosition + Vec3{ 0.0f, 1.6f, 0.0f }, EmberPreset::DashShockwave, 54);
                    if (ctx.audio) ctx.audio->playEffect3D(SoundEffect::ProjectileFire, tr->position, 0.85f, 34.0f, 0.9f);
                }
                addCameraTrauma(0.32f);
            }
        }
    }

    void SakuraOverlookDirective::onRealmBegin(GameplayContext& ctx)
    {
        RealmDirective::onRealmBegin(ctx);
        m_hud.directiveTitle = "Sakura Cavern Overlook";
        m_hud.objectiveText  = "Venture deeper into the blossom cavern";
    }

    bool SakuraOverlookDirective::onDrawGameHud(Engine& engine, ui::AcheronUI& ui, ui::Rect vp)
    {
        using namespace ui;
        const ecs::EntityId playerId = engine.scene().findPrimaryAvatar();
        const StylizedRpgAvatar* rpg = nullptr;
        const ecs::TransformComponent* pTr = nullptr;
        if (playerId.isValid())
        {
            pTr = engine.scene().registry().tryGet<ecs::TransformComponent>(playerId);
            if (const auto* vc = engine.scene().registry().tryGet<ecs::VesselComponent>(playerId); vc && vc->instance)
                rpg = dynamic_cast<const StylizedRpgAvatar*>(vc->instance.get());
        }

        // 1. Top-Left: Circular Stylized Terrain Minimap + Quest Objective Tracker
        if (vp.w > 780.0f)
        {
            const Vec2 mc{ vp.x + 76.0f, vp.y + 76.0f };
            constexpr f32 kRad = 56.0f;
            ui.drawCircle(mc, kRad + 4.0f, Color::rgba(0.10f, 0.14f, 0.16f, 0.78f), Color::hex(0xE8DFC5), 2.0f, 10.0f);
            ui.drawCircle(mc, kRad, Color::rgba(0.24f, 0.46f, 0.34f, 0.92f), Color::rgba(0.85f, 0.92f, 0.82f, 0.45f), 1.0f);
            // Stylized terrain contour circles + cliff accent inside minimap
            ui.drawCircle({ mc.x - 14.0f, mc.y - 10.0f }, 26.0f, Color::rgba(0.34f, 0.58f, 0.40f, 0.65f));
            ui.drawCircle({ mc.x + 18.0f, mc.y + 8.0f },  20.0f, Color::rgba(0.14f, 0.24f, 0.22f, 0.55f));
            ui.drawTextAligned({ mc.x - 12.0f, mc.y - kRad + 2.0f, 24.0f, 14.0f }, "N", FontId::Bold, Color::hex(0xFFFBEB), TextAlign::Center, 0.0f);

            // Player directional chevron at minimap center
            const f32 yaw = rpg ? rpg->viewYaw() : 0.0f;
            const Vec2 f2{ std::sin(yaw) * 11.0f, -std::cos(yaw) * 11.0f };
            ui.drawLine(mc, { mc.x + f2.x, mc.y + f2.y }, 2.6f, Color::hex(0x38BDF8));
            ui.drawCircle(mc, 4.2f, Color::hex(0xFFFFFF), Color::hex(0x0EA5E9), 1.5f);

            // Quest Objective Header directly beneath minimap (clean floating shadow text + diamond icon)
            const f32 qx = vp.x + 24.0f;
            const f32 qy = mc.y + kRad + 22.0f;
            ui.drawRect({ qx, qy, 248.0f, 44.0f }, Color::rgba(0.08f, 0.10f, 0.13f, 0.56f), 6.0f, Color::rgba(0.95f, 0.88f, 0.68f, 0.38f), 1.0f);
            ui.drawCircle({ qx + 16.0f, qy + 15.0f }, 6.0f, Color::hex(0x60A5FA), Color::hex(0xFFFFFF), 1.2f, 2.0f);
            ui.drawText({ qx + 30.0f, qy + 6.0f }, "Explore the Blossom Cavern", FontId::Bold, Color::hex(0xFFFBEB));
            ui.drawText({ qx + 30.0f, qy + 24.0f }, "42m  |  Stylized Open-World Sample", FontId::Small, Color::hex(0xFDE68A));
        }

        // 2. Right Edge: 4-Character Party Roster Switcher ([1..4] live swap!)
        {
            const auto& roster = StylizedRpgAvatar::partyRoster();
            const i32 activeIdx = rpg ? rpg->activeMemberIndex() : 0;
            const f32 rx = vp.right() - 188.0f;
            f32 ry = vp.y + vp.h * 0.34f;

            for (int i = 0; i < 4; ++i)
            {
                const bool act = (i == activeIdx);
                const Rect row{ rx, ry, 170.0f, 40.0f };
                const Color elemCol = Color::hex(roster[static_cast<usize>(i)].badgeHex);
                ui.drawRect(row,
                    act ? Color::rgba(0.12f, 0.14f, 0.18f, 0.82f) : Color::rgba(0.08f, 0.10f, 0.14f, 0.52f),
                    7.0f, act ? Color::hex(0xFFFBEB) : Color::rgba(1.0f, 1.0f, 1.0f, 0.18f), act ? 1.5f : 1.0f, act ? 6.0f : 0.0f);

                // Elemental crest orb
                ui.drawCircle({ row.x + 22.0f, row.y + 20.0f }, 13.0f, elemCol.withAlpha(act ? 0.95f : 0.72f), Color::hex(0xFFFBEB), act ? 1.6f : 0.9f, act ? 4.0f : 0.0f);
                char eInit[2] = { roster[static_cast<usize>(i)].element[0], '\0' };
                ui.drawTextAligned({ row.x + 9.0f, row.y + 7.0f, 26.0f, 26.0f }, eInit, FontId::Bold, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);

                // Character name + hotkey chip
                ui.drawTextAligned({ row.x + 42.0f, row.y + 4.0f, 94.0f, 20.0f },
                    roster[static_cast<usize>(i)].name, FontId::Bold, act ? Color::hex(0xFFFFFF) : Color::hex(0xE2E8F0), TextAlign::Left, 0.0f);
                ui.drawTextAligned({ row.x + 42.0f, row.y + 21.0f, 94.0f, 16.0f },
                    roster[static_cast<usize>(i)].element, FontId::Small, elemCol, TextAlign::Left, 0.0f);

                const Rect keyChip{ row.right() - 26.0f, row.y + 10.0f, 20.0f, 20.0f };
                ui.drawRect(keyChip, act ? Color::hex(0xFFFBEB) : Color::rgba(0.15f, 0.18f, 0.22f, 0.82f), 4.0f);
                char kBuf[8]; std::snprintf(kBuf, sizeof(kBuf), "%d", i + 1);
                ui.drawTextAligned(keyChip, kBuf, FontId::Bold, act ? Color::hex(0x1E293B) : Color::hex(0xE2E8F0), TextAlign::Center, 0.0f);
                ry += 48.0f;
            }
        }

        // 3. Bottom-Center: Clean Stylized Emerald HP Bar & Level Badge
        {
            const auto& activeSpec = StylizedRpgAvatar::partyRoster()[static_cast<usize>(rpg ? rpg->activeMemberIndex() : 0)];
            const f32 barW = 286.0f;
            const f32 bx = vp.x + (vp.w - barW) * 0.5f;
            const f32 by = vp.bottom() - 46.0f;

            ui.drawText({ bx - 44.0f, by - 1.0f }, "Lv. 90", FontId::Bold, Color::hex(0xFFFBEB));
            const Rect hpBg{ bx, by + 2.0f, barW, 13.0f };
            ui.drawRect(hpBg, Color::rgba(0.08f, 0.10f, 0.12f, 0.78f), 4.0f, Color::rgba(1.0f, 1.0f, 1.0f, 0.35f), 1.0f);
            ui.drawRect({ hpBg.x + 1.0f, hpBg.y + 1.0f, (hpBg.w - 2.0f) * 0.86f, hpBg.h - 2.0f }, Color::hex(0x65D652), 3.0f);

            char hpLbl[64];
            std::snprintf(hpLbl, sizeof(hpLbl), "%d / %d", static_cast<int>(activeSpec.maxHp * 0.86f), activeSpec.maxHp);
            ui.drawTextAligned({ hpBg.x, hpBg.y - 2.0f, hpBg.w, hpBg.h + 4.0f }, hpLbl, FontId::Small, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
        }

        // 4. Bottom-Right: Circular Elemental Skill [E] & Elemental Burst [Q] Medallions
        {
            const f32 sCd = rpg ? rpg->skillTimer() : 0.0f;
            const f32 bCd = rpg ? rpg->burstTimer() : 0.0f;
            const auto& activeSpec = StylizedRpgAvatar::partyRoster()[static_cast<usize>(rpg ? rpg->activeMemberIndex() : 0)];
            const Color eCol = Color::hex(activeSpec.badgeHex);

            auto drawOrb = [&](Vec2 c, f32 rad, const char* key, const char* sym, f32 cd) {
                const bool ready = (cd <= 0.01f);
                ui.drawCircle(c, rad, ready ? Color::rgba(0.10f, 0.13f, 0.16f, 0.78f) : Color::rgba(0.06f, 0.07f, 0.09f, 0.85f),
                    ready ? eCol : Theme::textMuted, ready ? 2.2f : 1.2f, ready ? 8.0f : 0.0f);
                if (ready)
                {
                    ui.drawTextAligned({ c.x - rad, c.y - 10.0f, rad * 2.0f, 20.0f }, sym, FontId::Bold, Color::hex(0xFFFBEB), TextAlign::Center, 0.0f);
                }
                else
                {
                    char cb[16]; std::snprintf(cb, sizeof(cb), "%.1f", cd);
                    ui.drawTextAligned({ c.x - rad, c.y - 10.0f, rad * 2.0f, 20.0f }, cb, FontId::Bold, Theme::accentAmber, TextAlign::Center, 0.0f);
                }
                const Rect kp{ c.x - 11.0f, c.y + rad - 6.0f, 22.0f, 18.0f };
                ui.drawRect(kp, Color::hex(0xFFFBEB), 4.0f);
                ui.drawTextAligned(kp, key, FontId::Small, Color::hex(0x1E293B), TextAlign::Center, 0.0f);
            };

            drawOrb({ vp.right() - 122.0f, vp.bottom() - 56.0f }, 25.0f, "E", "SKILL", sCd);
            drawOrb({ vp.right() - 52.0f,  vp.bottom() - 62.0f }, 30.0f, "Q", "BURST", bCd);
        }

        // Subtle FPS / Latency badge top-right
        {
            char perf[48];
            std::snprintf(perf, sizeof(perf), "%.0f FPS", engine.timer().fps());
            ui.drawTextAligned({ vp.right() - 88.0f, vp.y + 16.0f, 72.0f, 18.0f }, perf, FontId::Small, Color::hex(0x86EFAC), TextAlign::Right, 0.0f);
        }

        (void)pTr;
        return true;
    }
}
