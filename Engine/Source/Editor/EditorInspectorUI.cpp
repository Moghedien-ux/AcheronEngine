#include <Acheron/Editor/EditorUI.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cstdio>

namespace acheron
{
    void EditorUI::drawReflectedProperties(AcheronObject& obj, f32 x, f32& y, f32 w)
    {
        using namespace ui;
        auto& ui = *m_ui;
        const TypeInfo* ti = ClassRegistry::instance().find(obj.className());
        if (!ti) return;
        const auto& props = ti->properties;
        for (const auto& p : props)
        {
            void* ptr = p.ptrGetter ? p.ptrGetter(&obj) : nullptr;
            if (!ptr) continue;
            ui.pushId(p.name);
            switch (p.type)
            {
                case PropertyType::Bool:
                {
                    bool& b = *static_cast<bool*>(ptr);
                    ui.checkbox("prop_b", { x, y, w, 22.0f }, p.displayName, b);
                    y += 24.0f;
                    break;
                }
                case PropertyType::Int:
                {
                    i32& iv = *static_cast<i32*>(ptr);
                    f32 fv = static_cast<f32>(iv);
                    if (ui.dragFloat("prop_i", { x, y, w, 22.0f }, p.displayName, fv, 0.25f, p.minVal, p.maxVal, "%.0f"))
                        iv = static_cast<i32>(std::round(fv));
                    y += 25.0f;
                    break;
                }
                case PropertyType::Float:
                {
                    f32& fv = *static_cast<f32*>(ptr);
                    ui.sliderFloat("prop_f", { x, y, w, 22.0f }, p.displayName, fv, p.minVal, p.maxVal, "%.2f");
                    y += 25.0f;
                    break;
                }
                case PropertyType::Vec3:
                {
                    Vec3& v = *static_cast<Vec3*>(ptr);
                    ui.vec3Control("prop_v3", { x, y, w, 22.0f }, p.displayName, v, p.step > 0.0f ? p.step : 0.05f);
                    y += 25.0f;
                    break;
                }
                case PropertyType::Color3:
                {
                    Vec3& c = *static_cast<Vec3*>(ptr);
                    ui.colorSwatch3("prop_c3", { x, y, w, 22.0f }, p.displayName, c);
                    y += 25.0f;
                    break;
                }
                case PropertyType::String:
                {
                    std::string& s = *static_cast<std::string*>(ptr);
                    ui.drawText({ x, y + 3.0f }, p.displayName, FontId::Small, Theme::textSecondary);
                    ui.textInput("prop_s", { x + 98.0f, y, (std::max)(40.0f, w - 98.0f), 22.0f }, s);
                    y += 26.0f;
                    break;
                }
            }
            ui.popId();
        }
    }

    void EditorUI::drawInspectorPanel(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;

        ui.drawRect(r, Theme::bgPanel, 0.0f);
        ui.drawLine({ r.x, r.y }, { r.x, r.bottom() }, 1.0f, Theme::borderSubtle);

        // Header
        const Rect hdr{ r.x, r.y, r.w, 30.0f };
        ui.drawRectGrad(hdr, Theme::bgHeaderTop, Theme::bgHeaderBot, 0.0f);
        ui.drawLine({ hdr.x, hdr.bottom() - 1.0f }, { hdr.right(), hdr.bottom() - 1.0f }, 1.0f, Theme::borderSubtle);
        ui.drawText({ hdr.x + 10.0f, hdr.y + 7.0f }, "ENTITY INSPECTOR", FontId::Bold, Theme::textPrimary);

        const Rect bodyRect{ r.x + 2.0f, hdr.bottom() + 2.0f, r.w - 4.0f, (std::max)(40.0f, r.bottom() - hdr.bottom() - 4.0f) };
        static f32 sLastContentH = 900.0f;
        const f32 scrollY = ui.beginScrollArea("inspector_scroll", bodyRect, sLastContentH);

        const f32 px = bodyRect.x + 8.0f;
        const f32 pw = bodyRect.w - 22.0f;
        const f32 startY = bodyRect.y + 6.0f - scrollY;
        f32 y = startY;

        auto& reg = engine.scene().registry();
        const auto e = engine.selectedEntity();

        if (!e.isValid() || !reg.isAlive(e))
        {
            // No entity selected -> show Realm Summary & Quick Create
            ui.drawRect({ px, y, pw, 88.0f }, Theme::bgSurface, 6.0f, Theme::borderSubtle, 1.0f);
            ui.drawText({ px + 10.0f, y + 10.0f }, "No Entity Selected", FontId::Bold, Theme::accentCyan);
            ui.drawText({ px + 10.0f, y + 32.0f }, "Click any 3D object in the Viewport or", FontId::Small, Theme::textSecondary);
            ui.drawText({ px + 10.0f, y + 48.0f }, "pick an entity in the Realm Outliner.", FontId::Small, Theme::textSecondary);

            char infoBuf[96];
            std::snprintf(infoBuf, sizeof(infoBuf), "Realm: %s (%zu entities)", engine.scene().name().c_str(), reg.entityCount());
            ui.drawText({ px + 10.0f, y + 66.0f }, infoBuf, FontId::Small, Theme::textMuted);
            y += 98.0f;

            if (auto* dir = engine.scene().directive())
            {
                if (ui.collapsingHeader("insp_dir", { px, y, pw, 24.0f }, "Active Realm Directive", true, Theme::accentAmber))
                {
                    y += 28.0f;
                    drawReflectedProperties(*dir, px + 4.0f, y, pw - 8.0f);
                }
                else y += 28.0f;
            }

            sLastContentH = (y - startY) + 40.0f;
            ui.endScrollArea();
            return;
        }

        // =====================================================================
        // Entity Header Card (Active, Name, Actions)
        // =====================================================================
        if (auto* tag = reg.tryGet<ecs::TagComponent>(e))
        {
            ui.drawRect({ px, y, pw, 62.0f }, Theme::bgSurface, 6.0f, Theme::borderSubtle, 1.0f);
            ui.checkbox("ent_act", { px + 8.0f, y + 6.0f, 24.0f, 22.0f }, "", tag->active);
            ui.textInput("ent_name", { px + 34.0f, y + 6.0f, pw - 102.0f, 22.0f }, tag->name, "Entity Name", FontId::Bold);

            char idBuf[24];
            std::snprintf(idBuf, sizeof(idBuf), "#%u", e.index);
            ui.drawRect({ px + pw - 62.0f, y + 7.0f, 54.0f, 20.0f }, Theme::bgPanelDeep, 4.0f, Theme::borderSubtle, 1.0f);
            ui.drawTextAligned({ px + pw - 62.0f, y + 7.0f, 54.0f, 20.0f }, idBuf, FontId::Mono, Theme::textMuted, TextAlign::Center, 0.0f);

            const f32 bw = (pw - 24.0f) / 4.0f;
            f32 bx = px + 6.0f;
            if (ui.button("ent_foc", { bx, y + 34.0f, bw, 22.0f }, "Focus"))
            {
                if (const auto* tr = reg.tryGet<ecs::TransformComponent>(e))
                    engine.camera().focusOn(tr->worldPosition, 6.0f);
            }
            bx += bw + 4.0f;
            if (ui.button("ent_gnd", { bx, y + 34.0f, bw, 22.0f }, "Ground"))
                engine.snapEntityToGround(e);
            bx += bw + 4.0f;
            if (ui.button("ent_dup", { bx, y + 34.0f, bw, 22.0f }, "Dup"))
            {
                engine.pushUndoSnapshot();
                engine.setSelectedEntity(engine.scene().duplicateEntity(e));
            }
            bx += bw + 4.0f;
            if (ui.button("ent_del", { bx, y + 34.0f, bw, 22.0f }, "Delete", ButtonStyle::accent(Theme::accentCrimson)))
            {
                engine.pushUndoSnapshot();
                engine.scene().destroyEntity(e);
                engine.setSelectedEntity(ecs::kNullEntity);
                sLastContentH = 400.0f;
                ui.endScrollArea();
                return;
            }
            y += 68.0f;
        }

        // =====================================================================
        // 1. Transform Component
        // =====================================================================
        if (auto* tr = reg.tryGet<ecs::TransformComponent>(e))
        {
            if (ui.collapsingHeader("hdr_tr", { px, y, pw, 24.0f }, "Transform", true, Theme::accentCyan))
            {
                y += 28.0f;
                bool changed = false;
                if (ui.vec3Control("tr_pos", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Position", tr->position, 0.05f, 0.0f)) changed = true;
                y += 26.0f;

                Vec3 euler = tr->rotation.toEulerDegrees();
                if (ui.vec3Control("tr_rot", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Rotation", euler, 0.5f, 0.0f))
                {
                    tr->rotation = Quat::fromEulerDegrees(euler);
                    changed = true;
                }
                y += 26.0f;

                const Vec3 prevScale = tr->scale;
                if (ui.vec3Control("tr_scl", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Scale", tr->scale, 0.02f, 1.0f))
                {
                    if (m_uniformScale)
                    {
                        f32 v = tr->scale.x;
                        if (std::abs(tr->scale.y - prevScale.y) > 1e-4f) v = tr->scale.y;
                        else if (std::abs(tr->scale.z - prevScale.z) > 1e-4f) v = tr->scale.z;
                        tr->scale = { v, v, v };
                    }
                    changed = true;
                }
                y += 26.0f;

                ui.checkbox("tr_unif", { px + 4.0f, y, 130.0f, 20.0f }, "Uniform Scale", m_uniformScale);
                if (ui.button("tr_rst", { px + pw - 96.0f, y, 92.0f, 20.0f }, "Reset TRS"))
                {
                    tr->position = Vec3::zero(); tr->rotation = Quat::identity(); tr->scale = Vec3::one();
                    changed = true;
                }
                y += 26.0f;

                if (changed) engine.scene().updateWorldTransforms();
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 2. C++ Gameplay Class (Vessel / Avatar)
        // =====================================================================
        if (auto* vc = reg.tryGet<ecs::VesselComponent>(e))
        {
            if (ui.collapsingHeader("hdr_vessel", { px, y, pw, 24.0f }, "C++ Gameplay Class (Vessel)", true, Theme::accentSky))
            {
                y += 28.0f;
                std::vector<std::string> classNames = { "(None)" };
                for (const auto* ti : ClassRegistry::instance().listByCategory(ClassCategory::Vessel)) classNames.push_back(ti->name);
                for (const auto* ti : ClassRegistry::instance().listByCategory(ClassCategory::Avatar)) classNames.push_back(ti->name);

                i32 clsIdx = 0;
                for (usize i = 1; i < classNames.size(); ++i)
                    if (classNames[i] == vc->className) clsIdx = static_cast<i32>(i);

                if (ui.comboBox("vc_cls", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Class", classNames, clsIdx))
                    vc->instantiate(clsIdx == 0 ? "" : classNames[static_cast<usize>(clsIdx)], e);
                y += 26.0f;

                if (vc->instance)
                    drawReflectedProperties(*vc->instance, px + 4.0f, y, pw - 8.0f);
                y += 4.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 3. Mesh Renderer & Per-Submesh Material Slots
        // =====================================================================
        if (auto* mr = reg.tryGet<ecs::MeshRendererComponent>(e))
        {
            if (ui.collapsingHeader("hdr_mesh", { px, y, pw, 24.0f }, "Mesh Renderer & Surfaces", true, Theme::accentAmber))
            {
                y += 28.0f;
                const auto meshNames = engine.assets().listMeshNames();
                i32 mIdx = 0;
                for (usize i = 0; i < meshNames.size(); ++i)
                    if (meshNames[i] == mr->meshName) mIdx = static_cast<i32>(i);
                if (!meshNames.empty() && ui.comboBox("mr_mesh", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Mesh", meshNames, mIdx))
                {
                    mr->meshName = meshNames[static_cast<usize>(mIdx)];
                    mr->mesh     = engine.assets().findMesh(mr->meshName);
                }
                y += 26.0f;

                const auto matNames = engine.assets().listMaterialNames();
                i32 matIdx = 0;
                for (usize i = 0; i < matNames.size(); ++i)
                    if (matNames[i] == mr->materialName) matIdx = static_cast<i32>(i);
                if (!matNames.empty() && ui.comboBox("mr_mat", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Material", matNames, matIdx))
                {
                    mr->materialName = matNames[static_cast<usize>(matIdx)];
                    mr->material     = engine.assets().findMaterial(mr->materialName);
                }
                y += 26.0f;

                ui.colorSwatch4("mr_tint", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Color Tint", mr->colorTint);
                y += 26.0f;

                ui.checkbox("mr_sub", { px + 4.0f, y, pw * 0.56f, 20.0f }, "Submesh Materials", mr->useMeshSubmeshMaterials);
                ui.checkbox("mr_shd", { px + pw * 0.58f, y, pw * 0.40f, 20.0f }, "Shadows", mr->castShadows);
                y += 24.0f;
                ui.checkbox("mr_vis", { px + 4.0f, y, pw * 0.45f, 20.0f }, "Visible", mr->visible);
                ui.checkbox("mr_wf",  { px + pw * 0.58f, y, pw * 0.40f, 20.0f }, "Wireframe", mr->wireframe);
                y += 24.0f;

                // Per-Submesh Material Slot Overrides!
                if (const Mesh* meshObj = engine.assets().getMesh(mr->mesh); meshObj && meshObj->subMeshes().size() > 1)
                {
                    ui.drawText({ px + 4.0f, y + 2.0f }, "Submesh Material Slot Overrides:", FontId::Small, Theme::accentCyan);
                    y += 18.0f;
                    const auto& subs = meshObj->subMeshes();
                    if (mr->materialOverrides.size() < subs.size()) mr->materialOverrides.resize(subs.size());

                    std::vector<std::string> slotOpts;
                    slotOpts.reserve(matNames.size() + 1);
                    slotOpts.push_back("(Default)");
                    for (const auto& mn : matNames) slotOpts.push_back(mn);

                    for (usize si = 0; si < subs.size() && si < 8; ++si)
                    {
                        ui.pushId(static_cast<u64>(si));
                        i32 sel = 0;
                        if (!mr->materialOverrides[si].empty())
                        {
                            for (usize k = 1; k < slotOpts.size(); ++k)
                                if (slotOpts[k] == mr->materialOverrides[si]) sel = static_cast<i32>(k);
                        }
                        std::string lbl = "Slot " + std::to_string(si) + ": " + subs[si].name.substr(0, 10);
                        if (ui.comboBox("sub_ov", { px + 4.0f, y, pw - 8.0f, 21.0f }, lbl, slotOpts, sel))
                        {
                            mr->materialOverrides[si] = (sel == 0) ? "" : slotOpts[static_cast<usize>(sel)];
                        }
                        ui.popId();
                        y += 24.0f;
                    }
                }

                // Inline Quick PBR Material Tweak + Jump to Surface Studio
                if (Material* mat = engine.assets().getMaterial(mr->material))
                {
                    ui.drawLine({ px + 4.0f, y + 2.0f }, { px + pw - 4.0f, y + 2.0f }, 1.0f, Theme::borderSubtle);
                    y += 8.0f;
                    ui.sliderFloat("qm_met", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Metallic", mat->metallic, 0.0f, 1.0f);
                    y += 23.0f;
                    ui.sliderFloat("qm_rgh", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Roughness", mat->roughness, 0.04f, 1.0f);
                    y += 23.0f;
                    if (ui.button("qm_open", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Edit Material in Surface Studio"))
                    {
                        m_editingMaterialName = mat->name;
                        m_activeBottomTab = 6;
                        showBottomDock = true;
                    }
                    y += 26.0f;
                }
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 4. AcheronScript (.achs)
        // =====================================================================
        if (auto* sc = reg.tryGet<ecs::ScriptComponent>(e))
        {
            if (ui.collapsingHeader("hdr_script", { px, y, pw, 24.0f }, "AcheronScript (.achs)", true, Theme::accentEmerald))
            {
                y += 28.0f;
                ui.checkbox("sc_en", { px + 4.0f, y, 100.0f, 20.0f }, "Enabled", sc->enabled);
                const Color stCol = sc->compileOk ? Theme::accentEmerald : Theme::accentCrimson;
                ui.drawRect({ px + pw - 110.0f, y, 106.0f, 20.0f }, stCol.withAlpha(0.18f), 4.0f, stCol, 1.0f);
                ui.drawTextAligned({ px + pw - 110.0f, y, 106.0f, 20.0f },
                    sc->compileOk ? "Compiled OK" : "Check Script", FontId::Small, stCol, TextAlign::Center, 0.0f);
                y += 25.0f;

                const auto scripts = engine.projectManager().listFilesWithExtension(".achs");
                std::vector<std::string> sNames;
                i32 sIdx = 0;
                for (usize i = 0; i < scripts.size(); ++i)
                {
                    sNames.push_back(scripts[i].relativePath);
                    if (scripts[i].relativePath == sc->scriptPath) sIdx = static_cast<i32>(i);
                }
                if (!sNames.empty() && ui.comboBox("sc_file", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Script", sNames, sIdx))
                {
                    sc->scriptPath = sNames[static_cast<usize>(sIdx)];
                    engine.reloadScriptFile(sc->scriptPath);
                }
                y += 26.0f;

                if (!sc->lastError.empty())
                {
                    ui.drawTextClipped({ px + 4.0f, y, pw - 8.0f, 18.0f }, sc->lastError, FontId::Small, Theme::accentCrimson, 0.0f);
                    y += 20.0f;
                }

                const f32 bw = (pw - 16.0f) / 3.0f;
                if (ui.button("sc_edit", { px + 4.0f, y, bw, 22.0f }, "Open IDE", ButtonStyle::accent(Theme::accentEmeraldDk)))
                    openScriptInStudio(engine, sc->scriptPath);
                if (ui.button("sc_rel", { px + 8.0f + bw, y, bw, 22.0f }, "Reload"))
                    engine.reloadScriptFile(sc->scriptPath);
                if (ui.button("sc_rm", { px + 12.0f + bw * 2.0f, y, bw, 22.0f }, "Remove"))
                { reg.remove<ecs::ScriptComponent>(e); }
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 5. Conduit Visual Scripting Graph
        // =====================================================================
        if (auto* cc = reg.tryGet<ecs::ConduitComponent>(e))
        {
            if (ui.collapsingHeader("hdr_cond", { px, y, pw, 24.0f }, "Conduit Visual Script", true, Theme::accentAmber))
            {
                y += 28.0f;
                ui.checkbox("cn_en", { px + 4.0f, y, 120.0f, 20.0f }, "Graph Active", cc->graph.enabled);
                char gBuf[48];
                std::snprintf(gBuf, sizeof(gBuf), "%zu Nodes / %zu Links", cc->graph.nodes.size(), cc->graph.links.size());
                ui.drawTextAligned({ px + 120.0f, y, pw - 124.0f, 20.0f }, gBuf, FontId::Small, Theme::textSecondary, TextAlign::Right, 0.0f);
                y += 24.0f;

                if (ui.button("cn_open", { px + 4.0f, y, pw - 82.0f, 24.0f }, "Open Conduit Graph Canvas", ButtonStyle::accent(Theme::accentAmberDk)))
                {
                    m_activeBottomTab = 2;
                    showBottomDock = true;
                }
                if (ui.button("cn_rm", { px + pw - 74.0f, y, 70.0f, 24.0f }, "Remove"))
                    reg.remove<ecs::ConduitComponent>(e);
                y += 30.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 6. Skeletal Animator Component
        // =====================================================================
        if (auto* anim = reg.tryGet<ecs::AnimatorComponent>(e))
        {
            if (ui.collapsingHeader("hdr_anim", { px, y, pw, 24.0f }, "Skeletal Animator", true, Color::hex(0xF472B6)))
            {
                y += 28.0f;
                const auto clips = engine.assets().listAnimationClipNames();
                i32 cIdx = 0;
                for (usize i = 0; i < clips.size(); ++i)
                    if (clips[i] == anim->activeClipName) cIdx = static_cast<i32>(i);
                if (!clips.empty() && ui.comboBox("an_clip", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Clip", clips, cIdx))
                    anim->playClip(clips[static_cast<usize>(cIdx)], anim->stateMachine.crossFadeDuration);
                y += 26.0f;

                ui.sliderFloat("an_spd", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Speed", anim->speed, 0.0f, 3.0f);
                y += 24.0f;
                ui.checkbox("an_pl", { px + 4.0f, y, pw * 0.48f, 20.0f }, "Playing", anim->playing);
                ui.checkbox("an_ik", { px + pw * 0.50f, y, pw * 0.48f, 20.0f }, "Foot IK", anim->enableFootIK);
                y += 24.0f;
                ui.checkbox("an_sk", { px + 4.0f, y, pw * 0.50f, 20.0f }, "Draw Bones", anim->drawSkeleton);
                if (ui.button("an_lab", { px + pw * 0.52f, y, pw * 0.46f, 22.0f }, "Rig Studio"))
                { m_activeBottomTab = 7; showBottomDock = true; }
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 7. Light Component
        // =====================================================================
        if (auto* lgt = reg.tryGet<ecs::LightComponent>(e))
        {
            if (ui.collapsingHeader("hdr_light", { px, y, pw, 24.0f }, "Light Emitter", true, Color::hex(0xFACC15)))
            {
                y += 28.0f;
                ui.checkbox("lg_en", { px + 4.0f, y, 120.0f, 20.0f }, "Enabled", lgt->enabled);
                if (ui.button("lg_rm", { px + pw - 74.0f, y, 70.0f, 20.0f }, "Remove"))
                { reg.remove<ecs::LightComponent>(e); }
                else
                {
                    y += 24.0f;
                    static const std::vector<std::string> kLTypes = { "Directional", "Point", "Spot" };
                    i32 lt = static_cast<i32>(lgt->type);
                    if (ui.comboBox("lg_tp", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Type", kLTypes, lt))
                        lgt->type = static_cast<ecs::LightType>(lt);
                    y += 26.0f;
                    ui.colorSwatch3("lg_col", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Color", lgt->color);
                    y += 26.0f;
                    ui.sliderFloat("lg_int", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Intensity", lgt->intensity, 0.0f, 80.0f);
                    y += 24.0f;
                    ui.sliderFloat("lg_rng", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Range", lgt->range, 1.0f, 100.0f);
                    y += 24.0f;
                    if (lgt->type == ecs::LightType::Spot)
                    {
                        ui.sliderFloat("lg_in",  { px + 4.0f, y, pw - 8.0f, 20.0f }, "Inner Cone", lgt->innerConeDeg, 2.0f, 80.0f); y += 24.0f;
                        ui.sliderFloat("lg_out", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Outer Cone", lgt->outerConeDeg, 5.0f, 89.0f); y += 24.0f;
                    }
                }
                y += 4.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 8. RigidBody Component
        // =====================================================================
        if (auto* rb = reg.tryGet<ecs::RigidBodyComponent>(e))
        {
            if (ui.collapsingHeader("hdr_rb", { px, y, pw, 24.0f }, "RigidBody Physics", true, Theme::accentViolet))
            {
                y += 28.0f;
                static const std::vector<std::string> kBTypes = { "Static", "Dynamic", "Kinematic" };
                i32 bt = static_cast<i32>(rb->type);
                if (ui.comboBox("rb_tp", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Body Type", kBTypes, bt))
                    rb->setType(static_cast<ecs::BodyType>(bt));
                y += 26.0f;

                f32 mass = rb->mass;
                if (ui.dragFloat("rb_mass", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Mass (kg)", mass, 0.1f, 0.05f, 5000.0f))
                    rb->setMass(mass);
                y += 24.0f;
                ui.sliderFloat("rb_rest", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Restitution", rb->restitution, 0.0f, 1.0f); y += 24.0f;
                ui.sliderFloat("rb_fric", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Friction", rb->friction, 0.0f, 1.5f); y += 24.0f;
                ui.checkbox("rb_grav", { px + 4.0f, y, pw * 0.48f, 20.0f }, "Use Gravity", rb->useGravity);
                ui.checkbox("rb_frz",  { px + pw * 0.50f, y, pw * 0.48f, 20.0f }, "Freeze Rot", rb->freezeRotation);
                y += 24.0f;

                char keBuf[80];
                std::snprintf(keBuf, sizeof(keBuf), "Vel (%.1f, %.1f, %.1f)  KE: %.1f J", rb->velocity.x, rb->velocity.y, rb->velocity.z, rb->kineticEnergy());
                ui.drawText({ px + 4.0f, y }, keBuf, FontId::Small, Theme::textMuted);
                y += 18.0f;

                if (ui.button("rb_imp", { px + 4.0f, y, pw - 84.0f, 22.0f }, "Apply Upward Impulse"))
                    rb->applyImpulse({ 0.0f, rb->mass * 8.0f, 0.0f });
                if (ui.button("rb_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove"))
                    reg.remove<ecs::RigidBodyComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 9. Full Production Collider Editor (+ Fit to Mesh Bounds!)
        // =====================================================================
        if (auto* col = reg.tryGet<ecs::ColliderComponent>(e))
        {
            if (ui.collapsingHeader("hdr_col", { px, y, pw, 24.0f }, "Physics Collider", true, Theme::accentEmerald))
            {
                y += 28.0f;
                static const std::vector<std::string> kShapes = { "Box", "Sphere", "Capsule", "Plane", "Triangle Mesh (BVH)" };
                i32 sh = static_cast<i32>(col->shape);
                if (ui.comboBox("col_sh", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Shape", kShapes, sh))
                    col->shape = static_cast<ecs::ColliderShape>(sh);
                y += 26.0f;

                if (col->shape == ecs::ColliderShape::Box)
                {
                    ui.vec3Control("col_ext", { px + 4.0f, y, pw - 8.0f, 22.0f }, "HalfExt", col->halfExtents, 0.02f, 0.5f);
                    y += 26.0f;
                }
                else if (col->shape == ecs::ColliderShape::Sphere)
                {
                    ui.dragFloat("col_rad", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Radius", col->radius, 0.02f, 0.05f, 50.0f);
                    y += 24.0f;
                }
                else if (col->shape == ecs::ColliderShape::Capsule)
                {
                    ui.dragFloat("col_rad", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Radius", col->radius, 0.02f, 0.05f, 50.0f); y += 24.0f;
                    ui.dragFloat("col_hgt", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Height", col->height, 0.02f, 0.1f, 50.0f); y += 24.0f;
                }

                ui.vec3Control("col_off", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Offset", col->offset, 0.02f, 0.0f);
                y += 26.0f;
                ui.checkbox("col_trg", { px + 4.0f, y, 130.0f, 20.0f }, "Is Trigger Volume", col->isTrigger);
                y += 24.0f;

                if (ui.button("col_fit", { px + 4.0f, y, pw - 84.0f, 22.0f }, "Fit Collider to Mesh Bounds", ButtonStyle::accent(Theme::accentEmeraldDk)))
                {
                    if (const auto* mr = reg.tryGet<ecs::MeshRendererComponent>(e))
                    {
                        if (const Mesh* m = engine.assets().getMesh(mr->mesh); m && m->bounds().isValid())
                        {
                            const Vec3 half = (m->bounds().max - m->bounds().min) * 0.5f;
                            const Vec3 ctr  = (m->bounds().max + m->bounds().min) * 0.5f;
                            col->halfExtents = { (std::max)(0.05f, half.x), (std::max)(0.05f, half.y), (std::max)(0.05f, half.z) };
                            col->radius      = (std::max)({ 0.05f, half.x, half.z });
                            col->height      = (std::max)(0.1f, half.y * 2.0f);
                            col->offset      = ctr;
                            ACH_LOG_INFO("Physics", "Fitted collider to mesh bounds ({:.2f}, {:.2f}, {:.2f}).",
                                col->halfExtents.x, col->halfExtents.y, col->halfExtents.z);
                        }
                    }
                }
                if (ui.button("col_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove"))
                    reg.remove<ecs::ColliderComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 10. Ember HDR VFX Emitter
        // =====================================================================
        if (auto* em = reg.tryGet<ecs::EmberEmitterComponent>(e))
        {
            if (ui.collapsingHeader("hdr_ember", { px, y, pw, 24.0f }, "Ember HDR VFX Emitter", false, Theme::accentAmber))
            {
                y += 28.0f;
                static const std::vector<std::string> kPresets = { "Campfire", "Arcane Sparks", "Aether Mist", "Golden Motes", "Dash Shockwave", "Snowfall", "Floating Petals" };
                i32 pr = static_cast<i32>(em->settings.preset);
                if (ui.comboBox("em_pre", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Preset", kPresets, pr))
                    em->settings = EmberEmitterSettings::fromPreset(static_cast<EmberPreset>(pr));
                y += 26.0f;
                ui.sliderFloat("em_rate", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Emit Rate", em->settings.emitRate, 0.0f, 200.0f, "%.0f/s"); y += 24.0f;
                ui.vec3Control("em_off",  { px + 4.0f, y, pw - 8.0f, 22.0f }, "Offset", em->settings.localOffset, 0.05f, 0.0f); y += 26.0f;
                if (ui.button("em_bst", { px + 4.0f, y, pw - 84.0f, 22.0f }, "Trigger Burst (45)", ButtonStyle::accent(Theme::accentAmberDk)))
                    em->burst(45);
                if (ui.button("em_rm",  { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove"))
                    reg.remove<ecs::EmberEmitterComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 11. AI Navigation Agent (A* Pathfinding Waypoints)
        // =====================================================================
        if (auto* nav = reg.tryGet<ecs::NavAgentComponent>(e))
        {
            if (ui.collapsingHeader("hdr_nav", { px, y, pw, 24.0f }, "AI Navigation Agent (A*)", false, Theme::accentViolet))
            {
                y += 28.0f;
                ui.checkbox("nv_en",  { px + 4.0f, y, pw * 0.48f, 20.0f }, "Active", nav->enabled);
                ui.checkbox("nv_lp",  { px + pw * 0.50f, y, pw * 0.48f, 20.0f }, "Loop Patrol", nav->loopWaypoints);
                y += 24.0f;
                ui.sliderFloat("nv_spd", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Move Speed", nav->moveSpeed, 0.5f, 15.0f); y += 24.0f;
                ui.sliderFloat("nv_trn", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Turn Speed", nav->turnSpeed, 1.0f, 15.0f); y += 24.0f;

                char wpBuf[64];
                std::snprintf(wpBuf, sizeof(wpBuf), "Waypoints: %zu  |  Active Path Nodes: %zu", nav->waypoints.size(), nav->activePath.size());
                ui.drawText({ px + 4.0f, y }, wpBuf, FontId::Small, Theme::textSecondary);
                y += 20.0f;

                if (ui.button("nv_addwp", { px + 4.0f, y, pw - 8.0f, 22.0f }, "+ Add Waypoint at Camera Ground", ButtonStyle::accent(Theme::accentViolet)))
                {
                    Vec3 pt = engine.camera().position() + engine.camera().forward() * 6.0f;
                    pt.y = engine.scene().sampleGroundHeight(pt.x, pt.z);
                    nav->waypoints.push_back(pt);
                    nav->repathTimer = 0.0f;
                }
                y += 25.0f;
                if (ui.button("nv_clr", { px + 4.0f, y, pw - 84.0f, 22.0f }, "Clear Waypoints"))
                { nav->waypoints.clear(); nav->activePath.clear(); }
                if (ui.button("nv_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove"))
                    reg.remove<ecs::NavAgentComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 12. Audio Source Component
        // =====================================================================
        if (auto* aud = reg.tryGet<ecs::AudioSourceComponent>(e))
        {
            if (ui.collapsingHeader("hdr_aud", { px, y, pw, 24.0f }, "Audio Source", false, Theme::accentSky))
            {
                y += 28.0f;
                ui.checkbox("au_col", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Play On Collision", aud->playOnCollision); y += 24.0f;
                ui.sliderFloat("au_vol", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Volume", aud->volume, 0.0f, 1.0f); y += 24.0f;
                ui.sliderFloat("au_pit", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Pitch",  aud->pitch,  0.5f, 2.0f); y += 24.0f;
                if (ui.button("au_test", { px + 4.0f, y, pw - 84.0f, 22.0f }, "Test Play SFX", ButtonStyle::accent(Theme::accentCyanDk)))
                    engine.audio().playEffect(SoundEffect::UiClick, aud->volume);
                if (ui.button("au_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove"))
                    reg.remove<ecs::AudioSourceComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // 13. Procedural Behavior & Motion Track
        // =====================================================================
        if (auto* beh = reg.tryGet<ecs::BehaviorComponent>(e))
        {
            if (ui.collapsingHeader("hdr_beh", { px, y, pw, 24.0f }, "Procedural Behavior", false, Theme::accentCyan))
            {
                y += 28.0f;
                static const std::vector<std::string> kBhs = { "None", "Spin", "HoverBob", "OrbitOrigin", "Pendulum", "PulseEmissive" };
                i32 bi = static_cast<i32>(beh->type);
                if (ui.comboBox("bh_tp", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Mode", kBhs, bi))
                    beh->type = static_cast<ecs::BehaviorType>(bi);
                y += 26.0f;
                ui.sliderFloat("bh_spd", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Speed", beh->speed, 0.0f, 10.0f); y += 24.0f;
                ui.sliderFloat("bh_amp", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Amplitude", beh->amplitude, 0.0f, 10.0f); y += 24.0f;
                if (ui.button("bh_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove"))
                    reg.remove<ecs::BehaviorComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* mt = reg.tryGet<ecs::MotionTrackComponent>(e))
        {
            if (ui.collapsingHeader("hdr_mt", { px, y, pw, 24.0f }, "Multi-Track Sequencer", false, Theme::accentCyan))
            {
                y += 28.0f;
                char mtBuf[64];
                std::snprintf(mtBuf, sizeof(mtBuf), "%zu Keyframes | Duration %.1fs", mt->keyframes.size(), mt->duration);
                ui.drawText({ px + 4.0f, y }, mtBuf, FontId::Small, Theme::textSecondary);
                y += 20.0f;
                ui.checkbox("mt_pc", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Preview Cinematic Camera", mt->previewCamera);
                y += 24.0f;
                if (ui.button("mt_open", { px + 4.0f, y, pw - 84.0f, 22.0f }, "Open Sequencer Timeline", ButtonStyle::accent(Theme::accentCyanDk)))
                { m_activeBottomTab = 5; showBottomDock = true; }
                if (ui.button("mt_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove"))
                    reg.remove<ecs::MotionTrackComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // Acheron 7.0: Projected PBR Decal
        // =====================================================================
        if (auto* dc = reg.tryGet<ecs::DecalComponent>(e))
        {
            if (ui.collapsingHeader("hdr_decal", { px, y, pw, 24.0f }, "Projected PBR Decal", true, Theme::accentCyan))
            {
                y += 28.0f;
                static const std::vector<std::string> kDecals = {
                    "Ancient Runes", "Frost Patch", "Scorch Mark", "Moss Overgrowth", "Cracked Stone", "Ochre Glyph", "Blood Scratch", "Bullet Crater"
                };
                i32 dIdx = static_cast<i32>(dc->kind);
                if (ui.comboBox("dc_kind", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Pattern", kDecals, dIdx))
                    dc->kind = static_cast<ecs::DecalKind>(dIdx);
                y += 26.0f;
                ui.colorSwatch4("dc_col", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Tint & Alpha", dc->color); y += 26.0f;
                ui.colorSwatch3("dc_em",  { px + 4.0f, y, pw - 8.0f, 22.0f }, "Emissive", dc->emissiveColor); y += 26.0f;
                ui.sliderFloat("dc_es",   { px + 4.0f, y, pw - 8.0f, 20.0f }, "Glow Str", dc->emissiveStrength, 0.0f, 6.0f); y += 24.0f;
                ui.checkbox("dc_en",      { px + 4.0f, y, 100.0f, 20.0f }, "Enabled", dc->enabled);
                if (ui.button("dc_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::DecalComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // Acheron 7.0: Trigger Volume
        // =====================================================================
        if (auto* tv = reg.tryGet<ecs::TriggerVolumeComponent>(e))
        {
            if (ui.collapsingHeader("hdr_trig", { px, y, pw, 24.0f }, "Trigger Volume", true, Theme::accentViolet))
            {
                y += 28.0f;
                static const std::vector<std::string> kActs = { "Post Banner", "Play Cutscene", "Open Door", "Light Braziers", "Damage Hazard", "Checkpoint" };
                i32 aIdx = static_cast<i32>(tv->action);
                if (ui.comboBox("tv_act", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Action", kActs, aIdx))
                    tv->action = static_cast<ecs::TriggerActionKind>(aIdx);
                y += 26.0f;
                ui.vec3Control("tv_ext", { px + 4.0f, y, pw - 8.0f, 22.0f }, "HalfExt", tv->halfExtents, 0.1f, 2.5f); y += 26.0f;
                ui.textInput("tv_msg",  { px + 4.0f, y, pw - 8.0f, 22.0f }, tv->bannerMessage, "Banner message..."); y += 26.0f;
                ui.checkbox("tv_one",   { px + 4.0f, y, 96.0f, 20.0f }, "One-Shot", tv->oneShot);
                if (ui.button("tv_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::TriggerVolumeComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // Acheron 7.0: World Interactable ([E] Levers, Doors, Braziers, Relics)
        // =====================================================================
        if (auto* ic = reg.tryGet<ecs::InteractableComponent>(e))
        {
            if (ui.collapsingHeader("hdr_inter", { px, y, pw, 24.0f }, "World Interactable [E]", true, Theme::accentAmber))
            {
                y += 28.0f;
                static const std::vector<std::string> kIActs = { "Examine", "Toggle Door", "Light Brazier", "Collect Item", "Cutscene", "Save Checkpoint" };
                i32 iIdx = static_cast<i32>(ic->action);
                if (ui.comboBox("ic_act", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Action", kIActs, iIdx))
                    ic->action = static_cast<ecs::InteractActionKind>(iIdx);
                y += 26.0f;
                ui.textInput("ic_pr",  { px + 4.0f, y, pw - 8.0f, 22.0f }, ic->promptText, "[E] Interact..."); y += 26.0f;
                ui.sliderFloat("ic_r", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Radius", ic->interactRadius, 1.0f, 10.0f, "%.1fm"); y += 24.0f;
                ui.checkbox("ic_rep",  { px + 4.0f, y, 100.0f, 20.0f }, "Repeatable", ic->repeatable);
                if (ui.button("ic_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::InteractableComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // Acheron 7.0: Combat Stats & Inventory
        // =====================================================================
        if (auto* cs = reg.tryGet<ecs::CombatStatsComponent>(e))
        {
            if (ui.collapsingHeader("hdr_combat", { px, y, pw, 24.0f }, "Combat Stats (HP/Stamina)", true, Theme::accentCrimson))
            {
                y += 28.0f;
                ui.sliderFloat("cs_hp",  { px + 4.0f, y, pw - 8.0f, 20.0f }, "Health",  cs->hp, 0.0f, cs->maxHp, "%.0f"); y += 23.0f;
                ui.sliderFloat("cs_st",  { px + 4.0f, y, pw - 8.0f, 20.0f }, "Stamina", cs->stamina, 0.0f, cs->maxStamina, "%.0f"); y += 23.0f;
                ui.sliderFloat("cs_arm", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Armor",   cs->armor, 0.0f, 0.8f, "%.2f"); y += 24.0f;
                ui.checkbox("cs_hst",    { px + 4.0f, y, 100.0f, 20.0f }, "Hostile AI", cs->isHostile);
                if (ui.button("cs_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::CombatStatsComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* inv = reg.tryGet<ecs::InventoryComponent>(e))
        {
            if (ui.collapsingHeader("hdr_inv", { px, y, pw, 24.0f }, "Inventory & Crafting", true, Theme::accentEmerald))
            {
                y += 28.0f;
                char ib[128];
                std::snprintf(ib, sizeof(ib), "Wood:%d | Stone:%d | Arrows:%d | Medkits:%d",
                    inv->countOf("Wood"), inv->countOf("Stone"), inv->countOf("Arrows"), inv->countOf("Medkit"));
                ui.drawText({ px + 4.0f, y }, ib, FontId::Small, Theme::textPrimary); y += 20.0f;
                if (ui.button("inv_arr", { px + 4.0f, y, 88.0f, 22.0f }, "+4 Arrows")) inv->addItem("Arrows", 4);
                if (ui.button("inv_wd",  { px + 96.0f, y, 78.0f, 22.0f }, "+10 Wood")) inv->addItem("Wood", 10);
                if (ui.button("inv_rm",  { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::InventoryComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // Acheron 8.0: Multi-Genre Production Components
        // =====================================================================
        if (auto* dest = reg.tryGet<ecs::DestructibleComponent>(e))
        {
            if (ui.collapsingHeader("hdr_dest", { px, y, pw, 24.0f }, "Destructible / Fracturable", true, Theme::accentAmber))
            {
                y += 28.0f;
                ui.sliderFloat("ds_hp", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Prop HP", dest->hp, 0.0f, dest->maxHp, "%.0f"); y += 24.0f;
                ui.textInput("ds_res",  { px + 4.0f, y, pw - 8.0f, 22.0f }, dest->harvestResource, "Harvest Resource"); y += 26.0f;
                if (ui.button("ds_shat", { px + 4.0f, y, pw - 84.0f, 22.0f }, "Test Shatter Debris", ButtonStyle::accent(Theme::accentAmberDk)))
                    engine.scene().shatterDestructible(e, Vec3::unitY(), engine.assets(), nullptr);
                if (ui.button("ds_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::DestructibleComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* grp = reg.tryGet<ecs::GrappleAnchorComponent>(e))
        {
            if (ui.collapsingHeader("hdr_grp", { px, y, pw, 24.0f }, "Grapple / Zipline Anchor", false, Theme::accentCyan))
            {
                y += 28.0f;
                ui.sliderFloat("gr_rng", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Range", grp->maxRange, 4.0f, 40.0f, "%.1fm"); y += 24.0f;
                ui.checkbox("gr_zip", { px + 4.0f, y, 100.0f, 20.0f }, "Zipline", grp->isZipline);
                if (ui.button("gr_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::GrappleAnchorComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* vlt = reg.tryGet<ecs::VaultableComponent>(e))
        {
            if (ui.collapsingHeader("hdr_vlt", { px, y, pw, 24.0f }, "Vaultable / Barricade", false, Theme::accentAmber))
            {
                y += 28.0f;
                ui.checkbox("vl_bar", { px + 4.0f, y, 118.0f, 20.0f }, "Drop Barricade", vlt->isBarricade);
                ui.checkbox("vl_drp", { px + 126.0f, y, 90.0f, 20.0f }, "Dropped", vlt->dropped); y += 24.0f;
                ui.sliderFloat("vl_r", { px + 4.0f, y, pw - 84.0f, 20.0f }, "Radius", vlt->interactRadius, 1.5f, 6.0f, "%.1fm");
                if (ui.button("vl_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::VaultableComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* obj = reg.tryGet<ecs::ObjectiveComponent>(e))
        {
            if (ui.collapsingHeader("hdr_obj", { px, y, pw, 24.0f }, "Objective & Skill-Check QTE", true, Theme::accentViolet))
            {
                y += 28.0f;
                ui.sliderFloat("ob_pr", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Progress", obj->progress, 0.0f, 1.0f, "%.2f"); y += 24.0f;
                ui.sliderFloat("ob_rt", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Rate/s",   obj->repairRate, 0.04f, 0.50f, "%.2f"); y += 24.0f;
                ui.checkbox("ob_dn",    { px + 4.0f, y, 110.0f, 20.0f }, "Completed", obj->completed);
                if (ui.button("ob_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::ObjectiveComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* wpn = reg.tryGet<ecs::WeaponLoadoutComponent>(e))
        {
            if (ui.collapsingHeader("hdr_wpn", { px, y, pw, 24.0f }, "Weapon Loadout & Build", true, Theme::accentCyan))
            {
                y += 28.0f;
                static const std::vector<std::string> kWpns = { "Pickaxe", "Assault Rifle", "Shotgun", "Recurve Bow" };
                i32 wi = static_cast<i32>(wpn->activeWeapon);
                if (ui.comboBox("wp_act", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Active", kWpns, wi))
                    wpn->activeWeapon = static_cast<ecs::WeaponKind>(wi);
                y += 26.0f;
                ui.checkbox("wp_bld", { px + 4.0f, y, 110.0f, 20.0f }, "Build Mode", wpn->buildMode);
                ui.checkbox("wp_fl",  { px + 118.0f, y, 110.0f, 20.0f }, "Flashlight", wpn->flashlightOn); y += 24.0f;
                char ab[64];
                std::snprintf(ab, sizeof(ab), "Rifle: %d  |  Shotgun: %d", wpn->rifleAmmo, wpn->shotgunAmmo);
                ui.drawText({ px + 4.0f, y + 2.0f }, ab, FontId::Small, Theme::textSecondary);
                if (ui.button("wp_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::WeaponLoadoutComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* net = reg.tryGet<ecs::NetworkIdentityComponent>(e))
        {
            if (ui.collapsingHeader("hdr_net", { px, y, pw, 24.0f }, "Network Identity (UDP)", false, Theme::accentEmerald))
            {
                y += 28.0f;
                char nb[64];
                std::snprintf(nb, sizeof(nb), "NetID: #%u  |  Owner: %s", net->netId, net->isLocalOwned ? "Local" : "Remote");
                ui.drawText({ px + 4.0f, y }, nb, FontId::Small, Theme::textPrimary); y += 20.0f;
                ui.checkbox("nt_own", { px + 4.0f, y, 115.0f, 20.0f }, "Local Owned", net->isLocalOwned);
                if (ui.button("nt_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::NetworkIdentityComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* wsc = reg.tryGet<ecs::WorldStreamCellComponent>(e))
        {
            if (ui.collapsingHeader("hdr_wsc", { px, y, pw, 24.0f }, "World Stream Cell & LOD", false, Theme::accentSky))
            {
                y += 28.0f;
                char wb[80];
                std::snprintf(wb, sizeof(wb), "Cell (%d, %d) | LOD%u | %s",
                    wsc->cellX, wsc->cellZ, wsc->activeLod, wsc->streamedIn ? "Streamed In" : "Culled");
                ui.drawText({ px + 4.0f, y }, wb, FontId::Small, wsc->streamedIn ? Theme::accentEmerald : Theme::textMuted); y += 22.0f;
                ui.sliderFloat("ws_cd", { px + 4.0f, y, pw - 84.0f, 20.0f }, "Cull", wsc->cullDist, 25.0f, 300.0f, "%.0fm");
                if (ui.button("ws_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::WorldStreamCellComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        // =====================================================================
        // Acheron 9.0: GPU Strand Hair, Crag Climbing & Physics Rope Tethers
        // =====================================================================
        if (auto* hair = reg.tryGet<ecs::HairStrandComponent>(e))
        {
            if (ui.collapsingHeader("hdr_hair", { px, y, pw, 24.0f }, "GPU Strand Hair (Marschner)", true, Theme::accentAmber))
            {
                y += 28.0f;
                ui.checkbox("hr_en", { px + 4.0f, y, 100.0f, 20.0f }, "Simulated", hair->enabled);
                if (ui.button("hr_rm", { px + pw - 74.0f, y, 70.0f, 20.0f }, "Remove"))
                { reg.remove<ecs::HairStrandComponent>(e); }
                else
                {
                    y += 24.0f;
                    f32 sc = static_cast<f32>(hair->strandCount);
                    if (ui.sliderFloat("hr_cnt", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Strands", sc, 64.0f, 512.0f, "%.0f"))
                        hair->strandCount = static_cast<u32>(sc);
                    y += 24.0f;
                    ui.sliderFloat("hr_len", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Length", hair->strandLength, 0.15f, 1.2f, "%.2fm"); y += 24.0f;
                    ui.sliderFloat("hr_wid", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Width",  hair->baseWidth, 0.004f, 0.03f, "%.3fm"); y += 24.0f;
                    ui.colorSwatch3("hr_rc", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Root Col", hair->rootColor); y += 26.0f;
                    ui.colorSwatch3("hr_tc", { px + 4.0f, y, pw - 8.0f, 22.0f }, "Tip Col",  hair->tipColor); y += 26.0f;
                }
            }
            else y += 28.0f;
        }

        if (auto* cl = reg.tryGet<ecs::ClimbableSurfaceComponent>(e))
        {
            if (ui.collapsingHeader("hdr_climb", { px, y, pw, 24.0f }, "Ice-Axe Crag Wall", true, Theme::accentCyan))
            {
                y += 28.0f;
                ui.checkbox("cl_en",  { px + 4.0f, y, 96.0f, 20.0f }, "Enabled", cl->enabled);
                ui.checkbox("cl_axe", { px + 104.0f, y, 100.0f, 20.0f }, "Req. Axe", cl->requiresIceAxe); y += 24.0f;
                ui.vec3Control("cl_ext", { px + 4.0f, y, pw - 8.0f, 22.0f }, "HalfExt", cl->halfExtents, 0.05f, 1.6f); y += 26.0f;
                ui.sliderFloat("cl_spd", { px + 4.0f, y, pw - 84.0f, 20.0f }, "Speed", cl->climbSpeed, 0.8f, 6.0f, "%.1fm/s");
                if (ui.button("cl_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::ClimbableSurfaceComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* rp = reg.tryGet<ecs::RopeTetherComponent>(e))
        {
            if (ui.collapsingHeader("hdr_rope", { px, y, pw, 24.0f }, "Physics Rope-Arrow Tether", true, Theme::accentAmber))
            {
                y += 28.0f;
                ui.checkbox("rp_teth", { px + 4.0f, y, 108.0f, 20.0f }, "Tethered", rp->tethered);
                ui.sliderFloat("rp_prg", { px + 114.0f, y, pw - 118.0f, 20.0f }, "Pull", rp->pullProgress, 0.0f, 1.0f, "%.2f"); y += 24.0f;
                ui.textInput("rp_tgt", { px + 4.0f, y, pw - 8.0f, 22.0f }, rp->targetEntityName, "Target Gate/Winch..."); y += 26.0f;
                ui.sliderFloat("rp_stf", { px + 4.0f, y, pw - 84.0f, 20.0f }, "Spring", rp->stiffness, 5.0f, 120.0f, "%.0f");
                if (ui.button("rp_rm", { px + pw - 74.0f, y, 70.0f, 22.0f }, "Remove")) reg.remove<ecs::RopeTetherComponent>(e);
                y += 28.0f;
            }
            else y += 28.0f;
        }

        if (auto* wz = reg.tryGet<ecs::WindZoneComponent>(e))
        {
            if (ui.collapsingHeader("hdr_wind", { px, y, pw, 24.0f }, "Wind Zone Emitter", true, Theme::accentEmerald))
            {
                y += 28.0f;
                ui.checkbox("wz_en",  { px + 4.0f, y, 88.0f, 20.0f }, "Active", wz->enabled);
                ui.checkbox("wz_rad", { px + 96.0f, y, 88.0f, 20.0f }, "Radial", wz->isRadial);
                if (ui.button("wz_rm", { px + pw - 74.0f, y, 70.0f, 20.0f }, "Remove")) reg.remove<ecs::WindZoneComponent>(e);
                else
                {
                    y += 24.0f;
                    ui.sliderFloat("wz_r",   { px + 4.0f, y, pw - 8.0f, 20.0f }, "Radius", wz->radius, 1.0f, 45.0f, "%.1fm"); y += 24.0f;
                    ui.sliderFloat("wz_str", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Strength", wz->strength, -12.0f, 12.0f, "%.2f"); y += 24.0f;
                    ui.sliderFloat("wz_trb", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Turbulence", wz->turbulence, 0.0f, 3.0f, "%.2f"); y += 26.0f;
                }
            }
            else y += 28.0f;
        }

        if (auto* bu = reg.tryGet<ecs::BuoyancyComponent>(e))
        {
            if (ui.collapsingHeader("hdr_buoy", { px, y, pw, 24.0f }, "Ocean Buoyancy (Archimedes)", true, Theme::accentCyan))
            {
                y += 28.0f;
                ui.checkbox("bu_en", { px + 4.0f, y, 100.0f, 20.0f }, "Enabled", bu->enabled);
                if (ui.button("bu_rm", { px + pw - 74.0f, y, 70.0f, 20.0f }, "Remove")) reg.remove<ecs::BuoyancyComponent>(e);
                else
                {
                    y += 24.0f;
                    ui.sliderFloat("bu_frc", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Buoyancy", bu->buoyancyForce, 2.0f, 60.0f, "%.1f"); y += 24.0f;
                    ui.sliderFloat("bu_drg", { px + 4.0f, y, pw - 8.0f, 20.0f }, "WaterDrag", bu->waterLinearDrag, 0.1f, 8.0f, "%.2f"); y += 24.0f;
                    ui.sliderFloat("bu_tlt", { px + 4.0f, y, pw - 8.0f, 20.0f }, "WaveTilt", bu->waveTiltStrength, 0.0f, 1.5f, "%.2f"); y += 24.0f;
                    ui.sliderFloat("bu_off", { px + 4.0f, y, pw - 8.0f, 20.0f }, "SubmergeOff", bu->submergeOffset, -1.5f, 1.5f, "%.2fm"); y += 26.0f;
                }
            }
            else y += 28.0f;
        }

        if (auto* epc = reg.tryGet<ecs::EntityPartComponent>(e))
        {
            if (ui.collapsingHeader("hdr_parts", { px, y, pw, 24.0f }, "Detachable Parts & Weak-Points", true, Theme::accentCrimson))
            {
                y += 28.0f;
                char pInfo[96];
                std::snprintf(pInfo, sizeof(pInfo), "Parts: %u / %zu intact", epc->activePartCount(), epc->parts.size());
                ui.drawText({ px + 4.0f, y + 2.0f }, pInfo, FontId::Small, Theme::textSecondary);
                if (ui.button("ep_add", { px + pw - 150.0f, y, 72.0f, 20.0f }, "+Part"))
                {
                    ecs::EntityPartSpec sp{};
                    sp.name = "ArmorPlate_" + std::to_string(epc->parts.size() + 1);
                    sp.damageMultiplier = (epc->parts.empty() ? 2.0f : 1.0f);
                    sp.isWeakPoint = epc->parts.empty();
                    epc->parts.push_back(std::move(sp));
                }
                if (ui.button("ep_rm", { px + pw - 74.0f, y, 70.0f, 20.0f }, "Remove")) reg.remove<ecs::EntityPartComponent>(e);
                else
                {
                    y += 24.0f;
                    const usize showN = (std::min)(epc->parts.size(), static_cast<usize>(4));
                    for (usize pi = 0; pi < showN; ++pi)
                    {
                        auto& p = epc->parts[pi];
                        char line[96];
                        std::snprintf(line, sizeof(line), "%s %s HP:%.0f/%.0f x%.1f",
                            p.name.c_str(), p.detached ? "[DET]" : (p.isWeakPoint ? "[WP]" : "[ARM]"),
                            p.hp, p.maxHp, p.damageMultiplier);
                        ui.drawTextClipped({ px + 6.0f, y, pw - 12.0f, 18.0f }, line, FontId::Small,
                            p.detached ? Theme::textMuted : (p.isWeakPoint ? Theme::accentAmber : Theme::textPrimary), 0.0f);
                        y += 19.0f;
                    }
                    if (ui.button("ep_rst", { px + 4.0f, y, pw - 8.0f, 20.0f }, "Restore All Detached Parts"))
                    {
                        for (auto& p : epc->parts) { p.hp = p.maxHp; p.detached = false; }
                    }
                    y += 24.0f;
                }
            }
            else y += 28.0f;
        }

        if (auto* mtc = reg.tryGet<ecs::MorphTargetComponent>(e))
        {
            if (ui.collapsingHeader("hdr_morph", { px, y, pw, 24.0f }, "Morph Target Blendshapes", true, Theme::accentViolet))
            {
                y += 28.0f;
                ui.checkbox("mt_en", { px + 4.0f, y, 90.0f, 20.0f }, "Enabled", mtc->enabled);
                if (ui.button("mt_add", { px + pw - 150.0f, y, 72.0f, 20.0f }, "+Channel"))
                {
                    if (mtc->weights.size() < 8u) { mtc->weights.push_back(0.0f); mtc->dirty = true; }
                }
                if (ui.button("mt_rm", { px + pw - 74.0f, y, 70.0f, 20.0f }, "Remove")) reg.remove<ecs::MorphTargetComponent>(e);
                else
                {
                    y += 24.0f;
                    const usize showW = (std::min)(mtc->weights.size(), static_cast<usize>(4));
                    for (usize wi = 0; wi < showW; ++wi)
                    {
                        std::string lbl = "Shape " + std::to_string(wi);
                        if (ui.sliderFloat("mt_w_" + std::to_string(wi), { px + 4.0f, y, pw - 8.0f, 19.0f },
                            lbl.c_str(), mtc->weights[wi], 0.0f, 1.0f, "%.2f"))
                        {
                            mtc->dirty = true;
                        }
                        y += 22.0f;
                    }
                    y += 4.0f;
                }
            }
            else y += 28.0f;
        }

        // =====================================================================
        // + Add Component Shadowed Popup Button
        // =====================================================================
        y += 6.0f;
        const Rect addBtnR{ px, y, pw, 28.0f };
        const u64 addPopId = ui.makeId("insp_add_comp_pop");
        if (ui.button("insp_add_comp", addBtnR, "+ Add Component", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            ui.openPopup(addPopId, { addBtnR.x, addBtnR.bottom() + 4.0f });
        }
        y += 36.0f;

        if (ui.isPopupOpen(addPopId))
        {
            const Vec2 anchor = ui.popupAnchor();
            ui.deferPopupDraw([this, &engine, addPopId, anchor, e]() {
                auto& u = *m_ui;
                auto& r2 = engine.scene().registry();
                if (!r2.isAlive(e)) { u.closePopup(addPopId); return; }

                struct CompOpt { const char* name; bool exists; std::function<void()> addFn; };
                std::vector<CompOpt> opts = {
                    { "Mesh Renderer", r2.has<ecs::MeshRendererComponent>(e), [&]() {
                        auto& c = r2.emplace<ecs::MeshRendererComponent>(e);
                        c.meshName = "Cube"; c.mesh = engine.assets().findMesh("Cube");
                        c.materialName = "StoneAshlar"; c.material = engine.assets().findMaterial("StoneAshlar");
                    }},
                    { "Light Emitter", r2.has<ecs::LightComponent>(e), [&]() { r2.emplace<ecs::LightComponent>(e); }},
                    { "RigidBody Physics", r2.has<ecs::RigidBodyComponent>(e), [&]() { r2.emplace<ecs::RigidBodyComponent>(e); }},
                    { "Physics Collider", r2.has<ecs::ColliderComponent>(e), [&]() { r2.emplace<ecs::ColliderComponent>(e); }},
                    { "AcheronScript (.achs)", r2.has<ecs::ScriptComponent>(e), [&]() {
                        auto& sc = r2.emplace<ecs::ScriptComponent>(e);
                        const auto allS = engine.projectManager().listFilesWithExtension(".achs");
                        if (!allS.empty()) sc.scriptPath = allS.front().relativePath;
                    }},
                    { "Conduit Visual Script", r2.has<ecs::ConduitComponent>(e), [&]() {
                        auto& cc = r2.emplace<ecs::ConduitComponent>(e);
                        cc.graph = ConduitGraph::createFloatingStonePreset();
                    }},
                    { "Ember HDR VFX Emitter", r2.has<ecs::EmberEmitterComponent>(e), [&]() {
                        auto& em = r2.emplace<ecs::EmberEmitterComponent>(e);
                        em.settings = EmberEmitterSettings::fromPreset(EmberPreset::ArcaneSparks);
                    }},
                    { "AI NavAgent (A*)", r2.has<ecs::NavAgentComponent>(e), [&]() { r2.emplace<ecs::NavAgentComponent>(e); }},
                    { "Audio Source", r2.has<ecs::AudioSourceComponent>(e), [&]() { r2.emplace<ecs::AudioSourceComponent>(e); }},
                    { "Procedural Behavior", r2.has<ecs::BehaviorComponent>(e), [&]() { r2.emplace<ecs::BehaviorComponent>(e); }},
                    { "Multi-Track Sequencer", r2.has<ecs::MotionTrackComponent>(e), [&]() {
                        auto& mt = r2.emplace<ecs::MotionTrackComponent>(e);
                        const auto* tr = r2.tryGet<ecs::TransformComponent>(e);
                        MotionKeyframe k0{}; k0.time = 0.0f; if (tr) { k0.position = tr->position; k0.rotationDeg = tr->rotation.toEulerDegrees(); k0.scale = tr->scale; }
                        MotionKeyframe k1 = k0; k1.time = 2.0f; k1.position.y += 1.5f;
                        MotionKeyframe k2 = k0; k2.time = 4.0f;
                        mt.keyframes = { k0, k1, k2 };
                    }},
                    { "C++ Gameplay Class (Vessel)", r2.has<ecs::VesselComponent>(e), [&]() { r2.emplace<ecs::VesselComponent>(e); }},
                    { "Projected PBR Decal", r2.has<ecs::DecalComponent>(e), [&]() { r2.emplace<ecs::DecalComponent>(e); }},
                    { "Trigger Volume", r2.has<ecs::TriggerVolumeComponent>(e), [&]() { r2.emplace<ecs::TriggerVolumeComponent>(e); }},
                    { "World Interactable [E]", r2.has<ecs::InteractableComponent>(e), [&]() { r2.emplace<ecs::InteractableComponent>(e); }},
                    { "Combat Stats (HP/Stamina)", r2.has<ecs::CombatStatsComponent>(e), [&]() { r2.emplace<ecs::CombatStatsComponent>(e); }},
                    { "Inventory & Crafting", r2.has<ecs::InventoryComponent>(e), [&]() { r2.emplace<ecs::InventoryComponent>(e); }},
                    { "Destructible Prop", r2.has<ecs::DestructibleComponent>(e), [&]() { r2.emplace<ecs::DestructibleComponent>(e); }},
                    { "Grapple / Zipline Anchor", r2.has<ecs::GrappleAnchorComponent>(e), [&]() { r2.emplace<ecs::GrappleAnchorComponent>(e); }},
                    { "Vaultable / Barricade", r2.has<ecs::VaultableComponent>(e), [&]() { r2.emplace<ecs::VaultableComponent>(e); }},
                    { "Objective (Skill-Check)", r2.has<ecs::ObjectiveComponent>(e), [&]() { r2.emplace<ecs::ObjectiveComponent>(e); }},
                    { "Weapon Loadout & Build", r2.has<ecs::WeaponLoadoutComponent>(e), [&]() { r2.emplace<ecs::WeaponLoadoutComponent>(e); }},
                    { "Network Identity (UDP)", r2.has<ecs::NetworkIdentityComponent>(e), [&]() {
                        auto& n = r2.emplace<ecs::NetworkIdentityComponent>(e); n.netId = 1000u + e.index;
                    }},
                    { "World Stream Cell", r2.has<ecs::WorldStreamCellComponent>(e), [&]() { r2.emplace<ecs::WorldStreamCellComponent>(e); }},
                    { "GPU Strand Hair", r2.has<ecs::HairStrandComponent>(e), [&]() { r2.emplace<ecs::HairStrandComponent>(e); }},
                    { "Ice-Axe Crag Wall", r2.has<ecs::ClimbableSurfaceComponent>(e), [&]() { r2.emplace<ecs::ClimbableSurfaceComponent>(e); }},
                    { "Rope-Arrow Tether", r2.has<ecs::RopeTetherComponent>(e), [&]() { r2.emplace<ecs::RopeTetherComponent>(e); }},
                    { "Wind Zone Emitter", r2.has<ecs::WindZoneComponent>(e), [&]() { r2.emplace<ecs::WindZoneComponent>(e); }},
                    { "Ocean Buoyancy", r2.has<ecs::BuoyancyComponent>(e), [&]() { r2.emplace<ecs::BuoyancyComponent>(e); }},
                    { "Detachable Entity Parts", r2.has<ecs::EntityPartComponent>(e), [&]() {
                        auto& epc = r2.emplace<ecs::EntityPartComponent>(e);
                        epc.parts.push_back(ecs::EntityPartSpec{ .name = "ArmorCore", .hp = 50.0f, .maxHp = 50.0f, .damageMultiplier = 1.8f, .isWeakPoint = true });
                    }},
                    { "Morph Target Blendshapes", r2.has<ecs::MorphTargetComponent>(e), [&]() {
                        auto& mt = r2.emplace<ecs::MorphTargetComponent>(e);
                        mt.weights = { 0.0f, 0.0f };
                    }}
                };

                const f32 ph = static_cast<f32>(opts.size()) * 22.0f + 12.0f;
                const Rect popR{ std::clamp(anchor.x, 4.0f, u.screenWidth() - 254.0f),
                                 std::clamp(anchor.y, 4.0f, (std::max)(4.0f, u.screenHeight() - ph - 6.0f)), 248.0f, ph };
                u.registerPanelRect(popR);
                u.drawRect(popR, Theme::bgElevated, 6.0f, Theme::borderStrong, 1.0f, 12.0f);

                f32 py = popR.y + 6.0f;
                for (const auto& o : opts)
                {
                    const Rect rr{ popR.x + 4.0f, py, popR.w - 8.0f, 20.0f };
                    const bool h = !o.exists && rr.contains(u.mousePos());
                    if (h) u.drawRect(rr, Theme::accentCyanDk.withAlpha(0.45f), 4.0f);
                    u.drawTextAligned(rr, o.name, FontId::Small,
                        o.exists ? Theme::textMuted : (h ? Color::hex(0xFFFFFF) : Theme::textPrimary), TextAlign::Left, 8.0f);
                    if (o.exists) u.drawTextAligned(rr, "Added", FontId::Small, Theme::textMuted, TextAlign::Right, 8.0f);
                    if (h && u.mousePressed(0))
                    {
                        o.addFn();
                        u.closePopup(addPopId);
                    }
                    py += 22.0f;
                }
                if (u.mousePressed(0) && !popR.contains(u.mousePos()))
                    u.closePopup(addPopId);
            });
        }

        sLastContentH = (y - startY) + 28.0f;
        ui.endScrollArea();
    }
}
