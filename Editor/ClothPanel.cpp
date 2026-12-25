// T23.2: the Clothing tab (Editor/ClothPanel.cpp).
// Turns all or part of any skinned mesh into GPU cloth without mutating the source asset.
// Reuses content::WeightSurface & content::brushWeights (Rig.h) for freedom, stiffness,
// body distance and selection painting with mirroring, smoothing, live preview and undo.
#include "EditorApp.h"
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Content/Garment.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Cloth.h>
#include <Acheron/World/Combat.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

namespace acheron::editor
{
    using namespace world;
    using ecs::EntityId;
    using ui::rgba;

    namespace
    {
        constexpr usize kMaxClothUndo = 32;

        u32 channelColor(content::GarmentPaintChannel ch, f32 v)
        {
            v = std::clamp(v, 0.0f, 1.0f);
            switch (ch)
            {
                case content::GarmentPaintChannel::Freedom:
                    // Red = pinned (0), green = free (1)
                    return rgba(static_cast<u8>(235.0f - 175.0f * v), static_cast<u8>(60.0f + 180.0f * v), 70);
                case content::GarmentPaintChannel::Stiffness:
                    // Blue = soft (0), orange = stiff (1)
                    return rgba(static_cast<u8>(50.0f + 200.0f * v), static_cast<u8>(110.0f + 70.0f * v), static_cast<u8>(235.0f - 185.0f * v));
                case content::GarmentPaintChannel::BodyDistance:
                    // Cyan = tight (0), magenta = far (1)
                    return rgba(static_cast<u8>(50.0f + 195.0f * v), static_cast<u8>(215.0f - 145.0f * v), 235);
                case content::GarmentPaintChannel::Select:
                    // Dim grey = body (0), bright green = selected garment (1)
                    return v >= 0.5f ? rgba(70, 235, 110) : rgba(120, 125, 135, 110);
            }
            return rgba(220, 220, 220);
        }

        std::string defaultGarmentPath(const std::string& name)
        {
            std::string file;
            for (const char c : name)
                file += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ' ') ? c : '_';
            if (file.empty()) file = "Garment";
            return std::string(content::kGarmentFolder) + file + ".achgarment";
        }
    }

    EntityId EditorApp::clothToolEntity()
    {
        if (!m_scene.isValid(m_selected)) return ecs::kNullEntity;
        const auto& reg = m_scene.registry();
        auto hasMesh = [&](EntityId e) { return reg.has<MeshRendererComponent>(e) && reg.has<SkinnedMeshComponent>(e); };
        if (hasMesh(m_selected)) return m_selected;
        // If character root is selected, prefer an existing ClothComponent child, then a coat/cape child, then first skinned child.
        EntityId firstSkinned = ecs::kNullEntity, coatLike = ecs::kNullEntity;
        for (const EntityId c : m_scene.childrenOf(m_selected))
        {
            if (!hasMesh(c)) continue;
            if (reg.has<ClothComponent>(c)) return c;
            if (firstSkinned == ecs::kNullEntity) firstSkinned = c;
            const std::string& nm = m_scene.name(c);
            if (nm.find("Coat") != std::string::npos || nm.find("Cape") != std::string::npos || nm.find("Cloth") != std::string::npos)
                coatLike = c;
        }
        return coatLike != ecs::kNullEntity ? coatLike : firstSkinned;
    }

    void EditorApp::pushClothUndo()
    {
        ClothToolSnapshot snap{};
        snap.recipe   = m_clothTool.recipe;
        snap.freedom  = m_clothTool.freedom;
        snap.stiffness = m_clothTool.stiffness;
        snap.distance = m_clothTool.distance;
        snap.selected = m_clothTool.selected;
        m_clothTool.undo.push_back(std::move(snap));
        if (m_clothTool.undo.size() > kMaxClothUndo) m_clothTool.undo.erase(m_clothTool.undo.begin());
        m_clothTool.redo.clear();
    }

    void EditorApp::syncClothComponentFromTool(EntityId e)
    {
        if (!m_scene.isValid(e)) return;
        auto& reg = m_scene.registry();
        // Apply to the active cloth entity (either `e` itself or its split `(Cloth)` child)
        EntityId target = e;
        if (!reg.has<ClothComponent>(target))
        {
            for (const EntityId c : m_scene.childrenOf(e))
                if (reg.has<ClothComponent>(c)) { target = c; break; }
        }
        auto* cc = reg.tryGet<ClothComponent>(target);
        if (!cc) return;
        const auto* mr = reg.tryGet<MeshRendererComponent>(target);
        const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr;
        if (mesh && m_clothTool.freedom.size() == mesh->cpuVertices.size())
        {
            const std::string p = world::packClothPaint(m_clothTool.freedom);
            const std::string s = world::packClothPaint(m_clothTool.stiffness);
            const std::string d = content::packBodyDistancePaint(m_clothTool.distance);
            if (cc->paint != p || cc->stiffnessPaint != s || cc->distancePaint != d)
            {
                cc->paint          = p;
                cc->stiffnessPaint = s;
                cc->distancePaint  = d;
                ++cc->paintRevision;
            }
        }
        const auto& r = m_clothTool.recipe;
        if (!r.path.empty()) (void)m_assets->setGarment(r);  // keep AssetDatabase recipe as single source of truth
        cc->garment           = r.path;
        cc->layer             = r.layer;
        cc->layerGap          = r.layerGap;
        cc->lodDistance       = r.lodDistance;
        cc->lodTransition     = r.lodTransition;
        cc->fallbackMode      = static_cast<i32>(r.fallback);
        cc->useProxy          = r.useProxy;
        cc->proxyMaxParticles = static_cast<i32>(r.proxyMaxParticles);
        cc->maxDistance       = r.maxDistance;
        cc->stretchStiffness  = r.stretchStiffness;
        cc->bendStiffness     = r.bendStiffness;
        cc->damping           = r.damping;
        cc->airDrag           = r.airDrag;
        cc->windStrength      = r.windStrength;
        cc->gravity           = r.gravity;
        cc->thickness         = r.thickness;
        cc->margin            = r.margin;
        cc->friction          = r.friction;
        cc->backstop          = r.backstop;
        cc->steps             = r.steps;
        cc->livePreview       = m_clothTool.livePreview;
        cc->painting          = m_clothTool.painting;
        m_dirty = true;
    }

    void EditorApp::undoClothTool(bool forward)
    {
        auto& from = forward ? m_clothTool.redo : m_clothTool.undo;
        auto& to   = forward ? m_clothTool.undo : m_clothTool.redo;
        if (from.empty()) { notify(forward ? "Nothing to redo in Clothing" : "Nothing to undo in Clothing"); return; }
        ClothToolSnapshot cur{ m_clothTool.recipe, m_clothTool.freedom, m_clothTool.stiffness, m_clothTool.distance, m_clothTool.selected };
        to.push_back(std::move(cur));
        ClothToolSnapshot next = std::move(from.back());
        from.pop_back();
        m_clothTool.recipe    = std::move(next.recipe);
        m_clothTool.freedom   = std::move(next.freedom);
        m_clothTool.stiffness = std::move(next.stiffness);
        m_clothTool.distance  = std::move(next.distance);
        m_clothTool.selected  = std::move(next.selected);
        syncClothComponentFromTool(clothToolEntity());
        notify(forward ? "Redo in Clothing" : "Undo in Clothing");
    }

    void EditorApp::saveGarments()
    {
        for (const std::string& path : m_clothTool.unsaved)
        {
            if (content::saveGarmentFile(*m_assets, path))
                ACH_LOG_INFO("Studio", "Saved garment {}", path);
            else
                ACH_LOG_ERROR("Studio", "Cannot write garment {}", path);
        }
        m_clothTool.unsaved.clear();
    }

    void EditorApp::followClothTool()
    {
        const EntityId e = clothToolEntity();
        if (e == m_clothTool.entity && m_scene.isValid(e)) return;
        if (m_clothTool.painting && m_scene.isValid(m_clothTool.entity))
            if (auto* oldCc = m_scene.registry().tryGet<ClothComponent>(m_clothTool.entity)) oldCc->painting = false;

        m_clothTool.entity      = e;
        m_clothTool.painting    = false;
        m_clothTool.stroke      = false;
        m_clothTool.surfaceMesh = 0;
        m_clothTool.undo.clear();
        m_clothTool.redo.clear();
        m_clothTool.freedom.clear();
        m_clothTool.stiffness.clear();
        m_clothTool.distance.clear();
        m_clothTool.selected.clear();
        m_clothTool.baseFreedom.clear();
        m_clothTool.baseStiffness.clear();
        m_clothTool.baseDistance.clear();
        if (!m_scene.isValid(e)) return;

        const auto& reg = m_scene.registry();
        const auto* mr = reg.tryGet<MeshRendererComponent>(e);
        const auto* sk = reg.tryGet<SkinnedMeshComponent>(e);
        const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr;
        const content::SkeletonAsset* skel = sk ? m_assets->skeleton(sk->skeleton.id) : nullptr;
        const auto* cc = reg.tryGet<ClothComponent>(e);
        if (!mesh) return;

        // Load existing recipe if attached, otherwise build a fresh default recipe for this entity.
        const content::GarmentRecipe* existing = (cc && !cc->garment.empty()) ? m_assets->garment(content::AssetDatabase::idFromPath(cc->garment)) : nullptr;
        if (existing)
        {
            m_clothTool.recipe = *existing;
        }
        else
        {
            content::GarmentRecipe r{};
            r.name          = m_scene.name(e);
            r.path          = defaultGarmentPath(r.name);
            r.sourceMesh    = mesh->path;
            r.skeleton      = skel ? skel->path : "";
            r.selectionMode = content::GarmentSelectionMode::WholeMesh;
            if (skel) r.bones = content::detectGarmentBones(*skel, *mesh);
            if (const auto* mat = m_assets->material(mr->material.id)) r.materials.push_back(mat->name);
            if (cc)
            {
                r.layer             = cc->layer;
                r.layerGap          = cc->layerGap;
                r.lodDistance       = cc->lodDistance;
                r.lodTransition     = cc->lodTransition;
                r.fallback          = cc->fallbackMode == 1 ? content::GarmentFallbackMode::PlainAnimation : content::GarmentFallbackMode::DynamicBones;
                r.useProxy          = cc->useProxy;
                r.proxyMaxParticles = static_cast<u32>(std::clamp(cc->proxyMaxParticles, 128, 2048));
                r.maxDistance       = cc->maxDistance;
                r.stretchStiffness  = cc->stretchStiffness;
                r.bendStiffness     = cc->bendStiffness;
                r.damping           = cc->damping;
                r.airDrag           = cc->airDrag;
                r.windStrength      = cc->windStrength;
                r.gravity           = cc->gravity;
                r.thickness         = cc->thickness;
                r.margin            = cc->margin;
                r.friction          = cc->friction;
                r.backstop          = cc->backstop;
                r.steps             = cc->steps;
            }
            m_clothTool.recipe = std::move(r);
        }

        // Compute unquantized baseline paint from bone weights (for sparse diff capture on brush stroke/save)
        // and overlay recipe paint (or existing ClothComponent paint when no recipe exists yet).
        const usize vCount = mesh->cpuVertices.size();
        const content::RigAsset* rig = skel ? m_assets->rig(skel->id) : nullptr;
        content::MeshData tmp{};
        tmp.vertices    = mesh->cpuVertices;
        tmp.indices     = mesh->cpuIndices;
        tmp.skinWeights = mesh->cpuSkinWeights;
        content::GarmentRecipe baseRec = m_clothTool.recipe;
        baseRec.paint.clear();
        content::computeGarmentPaint(tmp, skel, rig, baseRec, {}, m_clothTool.baseFreedom, m_clothTool.baseStiffness, m_clothTool.baseDistance);

        if (existing)
        {
            content::computeGarmentPaint(tmp, skel, rig, m_clothTool.recipe, {}, m_clothTool.freedom, m_clothTool.stiffness, m_clothTool.distance);
        }
        else
        {
            if (cc && !cc->paint.empty())          m_clothTool.freedom   = world::unpackClothPaint(cc->paint, vCount);
            if (cc && !cc->stiffnessPaint.empty()) m_clothTool.stiffness = world::unpackClothPaint(cc->stiffnessPaint, vCount);
            if (cc && !cc->distancePaint.empty())  m_clothTool.distance  = content::unpackBodyDistancePaint(cc->distancePaint, vCount);
            if (m_clothTool.freedom.size() != vCount)   m_clothTool.freedom   = m_clothTool.baseFreedom;
            if (m_clothTool.stiffness.size() != vCount) m_clothTool.stiffness = m_clothTool.baseStiffness;
            if (m_clothTool.distance.size() != vCount)  m_clothTool.distance  = m_clothTool.baseDistance;
        }
        m_clothTool.selected.assign(vCount, 1.0f);
    }

    void EditorApp::drawClothPanel()
    {
        followClothTool();
        const EntityId e = clothToolEntity();
        if (!m_scene.isValid(e))
        {
            m_ui.textWrapped("Select a skinned garment or character to turn all or part of its mesh into GPU cloth. "
                             "The source mesh is never modified; choices and paint are saved as a reusable .achgarment recipe.",
                             m_ui.style().textDim);
            return;
        }
        auto& reg = m_scene.registry();
        const auto* mr = reg.tryGet<MeshRendererComponent>(e);
        const auto* sk = reg.tryGet<SkinnedMeshComponent>(e);
        const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr;
        const content::SkeletonAsset* skel = sk ? m_assets->skeleton(sk->skeleton.id) : nullptr;
        const content::RigAsset* rig = skel ? m_assets->rig(skel->id) : nullptr;
        if (!mesh) return;

        auto& r = m_clothTool.recipe;
        const f32 whole = m_ui.availableWidth();
        const f32 half  = (whole - m_ui.style().itemSpacing) * 0.5f;
        const f32 third = (whole - 2.0f * m_ui.style().itemSpacing) / 3.0f;

        // Count body capsules available from all sibling skinned parts on this character
        u32 bodyCapsCount = 0;
        const EntityId charRoot = world::characterOf(m_scene, e);
        std::vector<EntityId> todo{ charRoot };
        for (usize i = 0; i < todo.size() && i < 128; ++i)
        {
            const auto* bsk = reg.tryGet<SkinnedMeshComponent>(todo[i]);
            const auto* bmr = reg.tryGet<MeshRendererComponent>(todo[i]);
            if (todo[i] != e && bsk && bmr && !reg.has<ClothComponent>(todo[i]))
                if (const content::MeshAsset* bm = m_assets->mesh(bmr->mesh.id); bm && !bm->cpuSkinWeights.empty())
                    bodyCapsCount += static_cast<u32>(content::bodiesOf(*m_assets, *bm, bsk->skeleton.id, 0.80f).size());
            for (const EntityId c : m_scene.childrenOf(todo[i])) todo.push_back(c);
        }

        const bool hasCloth = reg.has<ClothComponent>(e) ||
            std::any_of(m_scene.childrenOf(e).begin(), m_scene.childrenOf(e).end(), [&](EntityId c) { return reg.has<ClothComponent>(c); });

        m_ui.textf("{}   ({} verts){}", m_scene.name(e), mesh->cpuVertices.size(), hasCloth ? "   [CLOTH]" : "");
        m_ui.textDim(std::format("Body colliders: {} (from skeleton/Rig)  |  {}", bodyCapsCount, r.path));

        // ---- Top action row: Save / Load / Undo / Redo ----
        if (m_ui.button("Save Garment", { half, 0 }))
        {
            if (r.path.empty()) r.path = defaultGarmentPath(r.name.empty() ? m_scene.name(e) : r.name);
            content::captureGarmentPaint(r, mesh->cpuVertices, m_clothTool.freedom, m_clothTool.stiffness, m_clothTool.distance,
                                         m_clothTool.baseFreedom, m_clothTool.baseStiffness, m_clothTool.baseDistance);
            (void)m_assets->setGarment(r);
            if (content::saveGarmentFile(*m_assets, r.path))
            {
                m_clothTool.unsaved.erase(r.path);
                syncClothComponentFromTool(e);
                notify(std::format("Saved {} ({} painted overrides)", r.path, r.paint.size()));
            }
            else notify(std::format("Failed to save {}", r.path));
        }
        m_ui.tooltip("Saves the selection rules, painted freedom/stiffness/distance (by 3D position), layers and LOD to .achgarment.");
        m_ui.sameLine();
        if (m_ui.button("Load Garment", { half, 0 }))
        {
            const std::string path = r.path.empty() ? defaultGarmentPath(m_scene.name(e)) : r.path;
            if (const u64 gid = content::loadGarmentFile(*m_assets, path); gid != 0)
            {
                if (const content::GarmentRecipe* loaded = m_assets->garment(gid))
                {
                    pushClothUndo();
                    m_clothTool.recipe = *loaded;
                    const content::AppliedGarment app = content::applyGarmentToEntity(m_scene, *m_assets, e, m_clothTool.recipe);
                    if (app.error.empty())
                    {
                        m_clothTool.entity = ecs::kNullEntity;  // force paint reload from applied cloth
                        followClothTool();
                        notify(std::format("Loaded and applied {}", path));
                    }
                    else notify(std::format("Load failed: {}", app.error));
                }
            }
            else notify(std::format("No saved garment at {}", path));
        }
        m_ui.tooltip("Reloads the .achgarment recipe from disk and reapplies it to the current mesh.");

        if (m_ui.button("Undo##cloth", { half, 0 })) undoClothTool(false);
        m_ui.tooltip("Ctrl+Z while the Clothing tab is open.");
        m_ui.sameLine();
        if (m_ui.button("Redo##cloth", { half, 0 })) undoClothTool(true);

        m_ui.separator();

        // ---- 1. Selection & Conversion ----
        if (m_ui.collapsingHeader("1. Choose Garment Region##clothSel", true))
        {
            static const std::vector<std::string> kModes{ "Whole Mesh", "Material", "Bones", "Bone Group", "Brush" };
            i32 mode = static_cast<i32>(r.selectionMode);
            if (m_ui.combo("Choose By##clothMode", mode, kModes))
            {
                pushClothUndo();
                r.selectionMode = static_cast<content::GarmentSelectionMode>(mode);
            }
            if (r.selectionMode == content::GarmentSelectionMode::Material)
            {
                std::string matName = r.materials.empty() ? "" : r.materials[0];
                if (m_ui.inputText("Material Name##clothMat", matName))
                {
                    r.materials.clear();
                    if (!matName.empty()) r.materials.push_back(matName);
                }
            }
            else if (r.selectionMode == content::GarmentSelectionMode::Bones && skel)
            {
                m_ui.checkbox("Include Descendants##clothDesc", r.includeDescendants);
                m_ui.dragFloat("Weight Threshold##clothWThresh", r.boneWeightThreshold, 0.01f, 0.05f, 0.95f);
                drawBoneTree(*skel, [&](i32 b) {
                    const std::string& bn = skel->bones[static_cast<usize>(b)].name;
                    const bool in = std::find(r.bones.begin(), r.bones.end(), bn) != r.bones.end();
                    return in ? "[C] " + bn : bn;
                }, 110.0f);
                if (m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < skel->bones.size())
                {
                    const std::string& bn = skel->bones[static_cast<usize>(m_selectedBone)].name;
                    const bool in = std::find(r.bones.begin(), r.bones.end(), bn) != r.bones.end();
                    if (m_ui.button(in ? "Remove Bone##clothBone" : "Add Bone##clothBone", { half, 0 }))
                    {
                        pushClothUndo();
                        if (in) std::erase(r.bones, bn); else r.bones.push_back(bn);
                    }
                    m_ui.sameLine();
                }
                if (m_ui.button("Auto-Detect Bones##clothAutoBone", { m_selectedBone >= 0 ? half : whole, 0 }))
                {
                    pushClothUndo();
                    r.bones = content::detectGarmentBones(*skel, *mesh);
                    notify(std::format("Detected {} garment bone root(s)", r.bones.size()));
                }
            }
            // Show detected / confirmed garment bone chains in any mode so the user can review and trim non-garment chains (e.g. tail/ears).
            if (skel && !r.bones.empty())
            {
                m_ui.textDim(std::format("Garment bone chains ({}) — click to remove:", r.bones.size()));
                i32 removeIdx = -1;
                for (usize bi = 0; bi < r.bones.size(); ++bi)
                {
                    if (bi > 0 && (bi % 3) != 0) m_ui.sameLine();
                    if (m_ui.button(std::format("x {}##rmGB{}", r.bones[bi], bi), { third, 0 }))
                        removeIdx = static_cast<i32>(bi);
                }
                if (removeIdx >= 0)
                {
                    pushClothUndo();
                    r.bones.erase(r.bones.begin() + removeIdx);
                    m_clothTool.unsaved.insert(r.path);
                }
            }
            else if (r.selectionMode == content::GarmentSelectionMode::BoneGroup)
            {
                std::vector<std::string> groups{ "(none)" };
                i32 idx = 0;
                if (rig)
                {
                    for (usize i = 0; i < rig->groups.size(); ++i)
                    {
                        groups.push_back(rig->groups[i].name);
                        if (rig->groups[i].name == r.boneGroup) idx = static_cast<i32>(i) + 1;
                    }
                }
                if (m_ui.combo("Bone Group##clothGrp", idx, groups))
                {
                    pushClothUndo();
                    r.boneGroup = idx > 0 ? groups[static_cast<usize>(idx)] : "";
                }
            }
            else if (r.selectionMode == content::GarmentSelectionMode::Brush)
            {
                m_ui.textDim(std::format("{} places selected by brush. Use Paint Cloth -> Select.", r.brushPlaces.size()));
            }

            if (m_ui.button("Make Cloth", { half, 0 }))
            {
                beginEdit("Make Cloth");
                pushClothUndo();
                if (r.name.empty()) r.name = m_scene.name(e);
                if (r.path.empty()) r.path = defaultGarmentPath(r.name);
                r.sourceMesh = mesh->path;
                r.skeleton   = skel ? skel->path : "";
                if (r.selectionMode == content::GarmentSelectionMode::Brush)
                {
                    r.brushPlaces.clear();
                    for (usize i = 0; i < m_clothTool.selected.size() && i < mesh->cpuVertices.size(); ++i)
                        if (m_clothTool.selected[i] >= 0.5f) r.brushPlaces.push_back(mesh->cpuVertices[i].position);
                }
                (void)m_assets->setGarment(r);
                m_clothTool.unsaved.insert(r.path);
                const content::AppliedGarment app = content::applyGarmentToEntity(m_scene, *m_assets, e, r);
                if (app.error.empty())
                {
                    // Refresh paint & baseline arrays for the applied cloth mesh
                    if (const content::MeshAsset* cm = m_assets->mesh(app.clothMeshId))
                    {
                        content::MeshData cTmp{};
                        cTmp.vertices    = cm->cpuVertices;
                        cTmp.indices     = cm->cpuIndices;
                        cTmp.skinWeights = cm->cpuSkinWeights;
                        content::GarmentRecipe baseR = r;
                        baseR.paint.clear();
                        content::computeGarmentPaint(cTmp, skel, rig, baseR, {}, m_clothTool.baseFreedom, m_clothTool.baseStiffness, m_clothTool.baseDistance);
                        content::computeGarmentPaint(cTmp, skel, rig, r, {}, m_clothTool.freedom, m_clothTool.stiffness, m_clothTool.distance);
                        m_clothTool.surfaceMesh = 0;
                    }
                    notify(app.split ? "Split garment into seamless GPU cloth" : "Converted garment to GPU cloth");
                }
                else notify(std::format("Make Cloth failed: {}", app.error));
            }
            m_ui.tooltip("Turns the selected garment into GPU cloth with initial paint from bone weights, body colliders from the skeleton, and Dynamic Bones fallback.");
            m_ui.sameLine();
            if (m_ui.button("Revert to Skinned", { half, 0 }))
            {
                beginEdit("Revert Garment");
                m_clothTool.painting = false;
                content::revertGarmentOnEntity(m_scene, e);
                notify("Restored original skinned mesh");
            }
        }

        // ---- 2. Brush Painting (reuses content::WeightSurface & content::brushWeights) ----
        if (m_ui.collapsingHeader("2. Paint Cloth##clothPaintSec", true))
        {
            if (m_ui.button(m_clothTool.painting ? "Stop Painting##clothPaint" : "Paint Cloth##clothPaint", { whole, 0 }))
            {
                m_clothTool.painting = !m_clothTool.painting;
                if (m_clothTool.painting) stopWeightPaint();
                syncClothComponentFromTool(e);
            }
            m_ui.tooltip("Drag over the garment in the viewport. Reuses the Rig weight brush with mirror, smooth and live simulation preview.");

            static const std::vector<std::string> kChannels{ "Freedom", "Stiffness", "Body Distance", "Select" };
            i32 ch = static_cast<i32>(m_clothTool.channel);
            if (m_ui.combo("Channel##clothChan", ch, kChannels)) m_clothTool.channel = static_cast<content::GarmentPaintChannel>(ch);
            m_ui.checkbox("Smooth Brush##clothSmooth", m_clothTool.smooth);
            m_ui.sameLine();
            m_ui.checkbox("Both Sides##clothMirror", m_clothTool.mirrored);
            if (m_ui.checkbox("Live Preview##clothLive", m_clothTool.livePreview)) syncClothComponentFromTool(e);
            m_ui.tooltip("Keep GPU cloth simulating live while painting.");
            m_ui.dragFloat("Brush Radius (m)##clothRad", m_clothTool.radius, 0.002f, 0.01f, 2.0f);
            if (!m_clothTool.smooth)
            {
                const f32 hi = m_clothTool.channel == content::GarmentPaintChannel::BodyDistance ? content::kMaxPaintedBodyDistance : 1.0f;
                const char* lbl = m_clothTool.channel == content::GarmentPaintChannel::BodyDistance ? "Distance (m)##clothVal" : "Value##clothVal";
                m_clothTool.value = std::clamp(m_clothTool.value, 0.0f, hi);
                m_ui.dragFloat(lbl, m_clothTool.value, 0.005f, 0.0f, hi);
            }
            m_ui.dragFloat("Strength##clothStr", m_clothTool.strength, 0.01f, 0.02f, 1.0f);
            if (m_ui.button("Reset Paint from Bones", { whole, 0 }))
            {
                pushClothUndo();
                r.paint.clear();
                content::MeshData tmp{};
                tmp.vertices    = mesh->cpuVertices;
                tmp.indices     = mesh->cpuIndices;
                tmp.skinWeights = mesh->cpuSkinWeights;
                content::computeGarmentPaint(tmp, skel, rig, r, {}, m_clothTool.baseFreedom, m_clothTool.baseStiffness, m_clothTool.baseDistance);
                m_clothTool.freedom   = m_clothTool.baseFreedom;
                m_clothTool.stiffness = m_clothTool.baseStiffness;
                m_clothTool.distance  = m_clothTool.baseDistance;
                syncClothComponentFromTool(e);
                notify("Reset cloth paint from bone weights");
            }
        }

        // ---- 3. Material, Layers, Proxy & Far LOD ----
        if (m_ui.collapsingHeader("3. Physics, Layers & Far LOD##clothSim", true))
        {
            bool changed = false;
            auto applyPreset = [&](content::GarmentFabric fabric) {
                pushClothUndo();
                content::applyFabric(r, fabric);
                changed = true;
            };
            const f32 qtr = (whole - 3.0f * m_ui.style().itemSpacing) * 0.25f;
            if (m_ui.button("Silk", { qtr, 0 }))    applyPreset(content::GarmentFabric::Silk);
            m_ui.sameLine();
            if (m_ui.button("Cotton", { qtr, 0 }))  applyPreset(content::GarmentFabric::Cotton);
            m_ui.sameLine();
            if (m_ui.button("Coat", { qtr, 0 }))    applyPreset(content::GarmentFabric::Coat);
            m_ui.sameLine();
            if (m_ui.button("Leather", { qtr, 0 })) applyPreset(content::GarmentFabric::Leather);

            changed |= m_ui.dragInt("Layer (0=Inner)##clothLayer", r.layer, 0.05f, 0, 4);
            m_ui.tooltip("0 = shirt/inner, 1 = coat, 2 = cape/outer. Outer layers never penetrate inner layers.");
            changed |= m_ui.dragFloat("Layer Gap (m)##clothGap", r.layerGap, 0.001f, 0.002f, 0.08f);
            changed |= m_ui.dragFloat("Far LOD Distance (m)##clothLod", r.lodDistance, 0.5f, 0.0f, 200.0f);
            m_ui.tooltip("Beyond this distance, cloth smoothly hands off to Dynamic Bones or plain animation without jumping.");
            changed |= m_ui.dragFloat("LOD Blend (s)##clothLodT", r.lodTransition, 0.02f, 0.05f, 2.0f);
            static const std::vector<std::string> kFallbacks{ "Dynamic Bones", "Plain Animation" };
            i32 fb = static_cast<i32>(r.fallback);
            if (m_ui.combo("Far Fallback##clothFb", fb, kFallbacks)) { r.fallback = static_cast<content::GarmentFallbackMode>(fb); changed = true; }
            changed |= m_ui.checkbox("Coarse Proxy##clothProxy", r.useProxy);
            i32 maxP = static_cast<i32>(r.proxyMaxParticles);
            if (m_ui.dragInt("Proxy Particles##clothProxyP", maxP, 16.0f, 128, 2048)) { r.proxyMaxParticles = static_cast<u32>(maxP); changed = true; }
            changed |= m_ui.dragFloat("Body Margin (m)##clothMargin", r.margin, 0.002f, 0.0f, 0.25f);
            changed |= m_ui.dragFloat("Bend Stiffness##clothBend", r.bendStiffness, 0.01f, 0.0f, 1.0f);
            changed |= m_ui.dragFloat("Air Drag##clothDrag", r.airDrag, 0.05f, 0.0f, 20.0f);
            changed |= m_ui.dragFloat("Wind##clothWind", r.windStrength, 0.02f, 0.0f, 4.0f);
            changed |= m_ui.dragFloat("Thickness (mm)##clothThick", r.thickness, 0.1f, 0.0f, 30.0f);

            if (changed)
            {
                m_clothTool.unsaved.insert(r.path);
                syncClothComponentFromTool(e);
            }
            if (m_ui.button("Edit Bodies in Rig Tab", { whole, 0 }))
            {
                m_rightTab = kRigTab;
                m_rig.page = 1;
            }
            (void)third;
        }
    }

    bool EditorApp::paintClothTool(u32 viewport, bool hovered)
    {
        if (!m_clothTool.painting || m_rightTab != kClothTab) return false;
        const EntityId e = clothToolEntity();
        if (!m_scene.isValid(e)) { m_clothTool.painting = false; return false; }

        auto& reg = m_scene.registry();
        // Paint on the split cloth child if present, otherwise on `e` itself
        EntityId target = e;
        if (m_clothTool.channel != content::GarmentPaintChannel::Select && !reg.has<ClothComponent>(target))
        {
            for (const EntityId c : m_scene.childrenOf(e))
                if (reg.has<ClothComponent>(c)) { target = c; break; }
        }
        const auto* mr = reg.tryGet<MeshRendererComponent>(target);
        const auto* sk = reg.tryGet<SkinnedMeshComponent>(target);
        const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr;
        if (!mesh || mesh->cpuVertices.empty()) { m_clothTool.painting = false; return false; }

        const std::span<const u32> indices = std::span(mesh->cpuIndices).first(
            mesh->lods.empty() ? mesh->cpuIndices.size() : (std::min)(mesh->cpuIndices.size(), static_cast<usize>(mesh->lods[0].indexCount)));
        if (m_clothTool.surfaceMesh != mesh->id || m_clothTool.surface.placeOf.size() != mesh->cpuVertices.size())
        {
            m_clothTool.surface     = content::weightSurface(mesh->cpuVertices, indices);
            m_clothTool.surfaceMesh = mesh->id;
            m_clothTool.rest.resize(mesh->cpuVertices.size());
            for (usize i = 0; i < mesh->cpuVertices.size(); ++i) m_clothTool.rest[i] = mesh->cpuVertices[i].position;
            if (m_clothTool.freedom.size() != mesh->cpuVertices.size())
                m_clothTool.freedom = world::clothDefaultFreedom(mesh->cpuVertices, 0.03f);
            if (m_clothTool.stiffness.size() != mesh->cpuVertices.size())
                m_clothTool.stiffness.assign(mesh->cpuVertices.size(), 1.0f);
            if (m_clothTool.distance.size() != mesh->cpuVertices.size())
                m_clothTool.distance.assign(mesh->cpuVertices.size(), m_clothTool.recipe.margin);
            if (m_clothTool.selected.size() != mesh->cpuVertices.size())
                m_clothTool.selected.assign(mesh->cpuVertices.size(), 1.0f);
        }

        const std::vector<Vec3> pose = world::clothPose(*mesh, sk ? std::span<const Mat4>(sk->skinMatrices) : std::span<const Mat4>(), m_scene.transform(target).world, &m_jobs);
        std::vector<f32>& activeCh =
            m_clothTool.channel == content::GarmentPaintChannel::Freedom      ? m_clothTool.freedom :
            m_clothTool.channel == content::GarmentPaintChannel::Stiffness    ? m_clothTool.stiffness :
            m_clothTool.channel == content::GarmentPaintChannel::BodyDistance ? m_clothTool.distance :
                                                                                m_clothTool.selected;
        const f32 maxVal = m_clothTool.channel == content::GarmentPaintChannel::BodyDistance ? content::kMaxPaintedBodyDistance : 1.0f;

        // Draw heatmap wireframe overlay on the garment
        const EditorCamera& cam = m_viewports[viewport].camera;
        const Vec3 eye = cam.position.toFloat();
        for (usize t = 0; t + 2 < indices.size(); t += 3)
        {
            const Vec3 &a = pose[indices[t]], &b = pose[indices[t + 1]], &c = pose[indices[t + 2]];
            const f32 v = (activeCh[indices[t]] + activeCh[indices[t + 1]] + activeCh[indices[t + 2]]) / (3.0f * maxVal);
            const u32 col = channelColor(m_clothTool.channel, v);
            const Vec3 lift = (eye - a).normalized() * 0.002f;
            m_brushOverlay.line(a + lift, b + lift, col, false);
            m_brushOverlay.line(b + lift, c + lift, col, false);
        }

        const platform::InputState& in = m_window->input();
        if (in.mouseReleased[0] && m_clothTool.stroke)
        {
            m_clothTool.stroke = false;
            content::captureGarmentPaint(m_clothTool.recipe, mesh->cpuVertices, m_clothTool.freedom, m_clothTool.stiffness, m_clothTool.distance,
                                         m_clothTool.baseFreedom, m_clothTool.baseStiffness, m_clothTool.baseDistance);
            m_clothTool.unsaved.insert(m_clothTool.recipe.path);
            (void)m_assets->setGarment(m_clothTool.recipe);
        }

        Vec3 from{}, along{}, hit{};
        u32 hitTri = 0;
        if (!hovered || m_flying || !screenRay(viewport, in.mouseX, in.mouseY, from, along) ||
            !world::raycastCloth(pose, indices, from, along, hit, &m_jobs, &hitTri))
            return hovered || m_clothTool.stroke;

        m_brushOverlay.circle(hit, cam.right(), cam.up(), m_clothTool.radius,
                              m_clothTool.smooth ? rgba(230, 230, 230) : channelColor(m_clothTool.channel, m_clothTool.value / maxVal), true, 32);

        if (in.mousePressed[0] && !in.alt)
        {
            pushClothUndo();
            m_clothTool.stroke = true;
        }
        if (in.mouseDown[0] && m_clothTool.stroke)
        {
            // Map hit point to rest pose via barycentrics (exact RigPanel.cpp pattern -> never drifts while painting!)
            const u32* tri = &indices[static_cast<usize>(hitTri) * 3];
            const Vec3 u = pose[tri[1]] - pose[tri[0]], v = pose[tri[2]] - pose[tri[0]], q = hit - pose[tri[0]], n = Vec3::cross(u, v);
            const f32 area = (std::max)(n.lengthSq(), 1e-20f);
            const f32 b1 = Vec3::dot(Vec3::cross(q, v), n) / area;
            const f32 b2 = Vec3::dot(Vec3::cross(u, q), n) / area;
            const Vec3 atRest = m_clothTool.rest[tri[0]] * (1.0f - b1 - b2) + m_clothTool.rest[tri[1]] * b1 + m_clothTool.rest[tri[2]] * b2;
            const f32 scale = (std::max)(m_scene.transform(target).world.transformVector({ 0, 1, 0 }).length(), 1e-4f);
            const f32 strength = std::clamp(m_clothTool.strength * (std::min)(m_dt * 20.0f, 1.0f), 0.02f, 1.0f);
            if (content::brushGarmentChannel(m_clothTool.surface, m_clothTool.rest, atRest, m_clothTool.radius / scale,
                                             m_clothTool.value, strength, m_clothTool.smooth, m_clothTool.mirrored,
                                             activeCh, 0.0f, maxVal))
            {
                syncClothComponentFromTool(e);
            }
        }
        return true;
    }
}
