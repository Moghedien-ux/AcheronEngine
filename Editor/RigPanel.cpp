#include "EditorApp.h"
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Cloth.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Fur.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <functional>

// T23.3: the Rig tab. What it changes belongs to the skeleton, not to the scene: it has its own file, its own undo, and everything with that
// skeleton changes along.

namespace acheron::editor
{
    using namespace world;
    using ecs::EntityId;
    using ui::rgba;

    namespace
    {
        const std::vector<std::string> kPages{ "Sockets", "Bodies", "Groups", "Weights" };
        constexpr usize kMostUndo = 32;

        std::string lower(std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }

        u32 weightColor(f32 w)  // blue, green, red
        {
            w = std::clamp(w, 0.0f, 1.0f);
            const f32 r = std::clamp(w * 2.0f - 1.0f, 0.0f, 1.0f), b = std::clamp(1.0f - w * 2.0f, 0.0f, 1.0f), g = 1.0f - r - b;
            return rgba(static_cast<u8>(40 + 215 * r), static_cast<u8>(50 + 190 * g), static_cast<u8>(40 + 215 * b));
        }

        f32 weightOf(const content::SkinWeight& w, u32 bone) { f32 s = 0.0f; for (u32 k = 0; k < 4; ++k) if (w.joints[k] == bone) s += w.weights[k]; return s; }

    }

    // ---- what it is about -------------------------------------------------------------------------------------------
    EntityId EditorApp::rigEntity() const
    {
        if (!m_scene.isValid(m_selected)) return ecs::kNullEntity;
        const ecs::Registry& reg = m_scene.registry();
        const auto fits = [&](EntityId e) { const auto* s = reg.tryGet<SkinnedMeshComponent>(e); return s && m_assets->skeleton(s->skeleton.id); };
        std::vector<EntityId> todo{ m_selected };
        for (usize i = 0; i < todo.size() && i < 256; ++i)
        {
            if (fits(todo[i])) return todo[i];
            for (const EntityId c : m_scene.childrenOf(todo[i])) todo.push_back(c);
        }
        for (EntityId p = m_scene.parentOf(m_selected); m_scene.isValid(p); p = m_scene.parentOf(p))  // a sword in a hand
        {
            if (fits(p)) return p;
            for (const EntityId c : m_scene.childrenOf(p)) if (fits(c)) return c;
        }
        return ecs::kNullEntity;
    }

    content::RigAsset* EditorApp::editRig()
    {
        content::RigAsset* r = m_assets->editRig(m_rig.skeleton);
        if (r && !m_rig.open)
        {
            m_rig.undo.push_back(m_rig.clean);
            if (m_rig.undo.size() > kMostUndo) m_rig.undo.erase(m_rig.undo.begin());
            m_rig.redo.clear();
            m_rig.open = true;
        }
        if (r) m_rig.unsaved.insert(m_rig.skeleton);
        return r;
    }

    void EditorApp::undoRig(bool forward)
    {
        auto& from = forward ? m_rig.redo : m_rig.undo;
        auto& to   = forward ? m_rig.undo : m_rig.redo;
        if (from.empty()) { notify(forward ? "Nothing to redo in this rig" : "Nothing to undo in this rig"); return; }
        stopWeightPaint();
        if (const content::RigAsset* now = m_assets->rig(m_rig.skeleton)) to.push_back(*now);
        (void)m_assets->setRig(std::move(from.back()));
        from.pop_back();
        m_rig.open  = false;
        m_rig.clean = *m_assets->rig(m_rig.skeleton);
        m_rig.unsaved.insert(m_rig.skeleton);
        notify(forward ? "Redo in the rig" : "Undo in the rig");
    }

    void EditorApp::saveRigs()
    {
        for (const u64 id : m_rig.unsaved)
        {
            const content::RigAsset* r = m_assets->rig(id);
            if (!r) continue;
            if (!content::saveRigFile(*m_assets, id)) { notify(std::format("Cannot write {}", r->path)); ACH_LOG_ERROR("Studio", "Cannot write {}", r->path); return; }
            ACH_LOG_INFO("Studio", "Saved {}: {} sockets, {} bodies, {} groups, weights of {} meshes", r->path, r->sockets.size(), r->bodies.size(), r->groups.size(), r->weights.size());
        }
        if (!m_rig.unsaved.empty()) notify("Saved the rig");
        m_rig.unsaved.clear();
    }

    // Another character, or another version of the rig that did not come from here.
    void EditorApp::followRig()
    {
        const EntityId e = rigEntity();
        const auto* s = m_scene.isValid(e) ? m_scene.registry().tryGet<SkinnedMeshComponent>(e) : nullptr;
        const u64 skeleton = s ? s->skeleton.id : 0;
        if (m_rig.painting && (e != m_rig.paintEntity || !m_scene.isValid(e))) stopWeightPaint();
        if (skeleton != m_rig.skeleton)
        {
            m_rig.skeleton = skeleton;
            m_rig.undo.clear();
            m_rig.redo.clear();
            m_rig.open = false;
            m_rig.item = -1;
            m_rig.clean = {};
        }
        if (!skeleton) return;
        const content::RigAsset* r = m_assets->rig(skeleton);
        const bool busy = m_ui.anyItemActive() || m_gizmoDragAxis >= 0 || m_window->input().mouseDown[0];
        if (m_rig.open && !busy) m_rig.open = false;
        if (m_rig.open) return;
        if (r && r->revision != m_rig.clean.revision) m_rig.clean = *r;
        if (!r && m_rig.clean.skeleton.empty()) { m_rig.clean.skeleton = m_assets->pathOf(skeleton); m_rig.clean.name = m_assets->nameOf(skeleton); }
    }

    // ---- the tree of bones --------------------------------------------------------------------------------------------
    void EditorApp::drawBoneTree(const content::SkeletonAsset& skel, const std::function<std::string(i32)>& mark, f32 height)
    {
        m_ui.searchText("Search##boneSearch", m_boneSearch);
        m_ui.tooltip("Shows the bones whose name has this in it.");
        const usize n = skel.bones.size();
        if (m_ui.beginChild("SkelBoneTree##child", { 0.0f, height * m_ui.style().scale }, true))
        {
            if (const std::string wanted = lower(m_boneSearch); !wanted.empty())  // a plain list: branches would hide what was found
            {
                for (usize i = 0; i < n; ++i)
                    if (lower(skel.bones[i].name).find(wanted) != std::string::npos && m_ui.selectable(std::format("{}##bone{}", mark(static_cast<i32>(i)), i), m_selectedBone == static_cast<i32>(i)))
                        m_selectedBone = static_cast<i32>(i);
            }
            else
            {
                std::vector<std::vector<i32>> kids(n);
                std::vector<i32> roots;
                for (usize i = 0; i < n; ++i)
                {
                    const i32 p = skel.bones[i].parentIndex;
                    (p >= 0 && static_cast<usize>(p) < n ? kids[static_cast<usize>(p)] : roots).push_back(static_cast<i32>(i));
                }
                const auto draw = [&](auto&& self, i32 b) -> void {
                    const auto& below = kids[static_cast<usize>(b)];
                    bool clicked = false;
                    const bool open = m_ui.treeNode(mark(b), 0xDB0000u + static_cast<u32>(b), m_selectedBone == b, below.empty(), clicked, skel.bones[static_cast<usize>(b)].parentIndex < 0);
                    if (clicked) m_selectedBone = b;
                    if (!open) return;
                    for (const i32 c : below) self(self, c);
                    m_ui.treePop();
                };
                for (const i32 r : roots) draw(draw, r);
            }
        }
        m_ui.endChild();
    }

    // ---- the panel ------------------------------------------------------------------------------------------------------
    void EditorApp::drawRigPanel()
    {
        followRig();
        const EntityId e = rigEntity();
        const content::SkeletonAsset* skel = m_assets->skeleton(m_rig.skeleton);
        if (!skel || !m_scene.isValid(e))
        {
            m_ui.textWrapped("Select a character or a piece of its clothing: something with a skinned mesh. Sockets, bodies and bone groups made here belong to its skeleton, "
                             "and every character with that skeleton has them.", m_ui.style().textDim);
            return;
        }
        const f32 whole = m_ui.availableWidth(), third = (whole - 2.0f * m_ui.style().itemSpacing) / 3.0f;
        const content::RigAsset* rig = m_assets->rig(m_rig.skeleton);
        const bool unsaved = m_rig.unsaved.contains(m_rig.skeleton);
        m_ui.textf("{}   {} bones{}", skel->name, skel->bones.size(), unsaved ? "   not saved" : "");
        m_ui.textDim(rig ? rig->path : std::string("No rig yet: the first change makes one."));
        if (m_ui.button("Save Rig", { third, 0 })) saveRigs();
        m_ui.tooltip("Also done when the scene is saved.");
        m_ui.sameLine();
        if (m_ui.button("Undo##rig", { third, 0 })) undoRig(false);
        m_ui.tooltip("Ctrl+Z while this tab is open.");
        m_ui.sameLine();
        if (m_ui.button("Redo##rig", { third, 0 })) undoRig(true);
        if (const i32 before = m_rig.page; m_ui.tabBar("##rigPages", kPages, m_rig.page) || before != m_rig.page) { m_rig.item = -1; if (m_rig.page != 3) stopWeightPaint(); }

        rig = m_assets->rig(m_rig.skeleton);
        const content::MeshAsset* mesh = nullptr;
        if (const auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(e)) mesh = m_assets->mesh(mr->mesh.id);
        std::vector<bool> marked(skel->bones.size(), false);
        const auto mark = [&](const std::string& bone) { if (const i32 b = skel->findBone(bone); b >= 0) marked[static_cast<usize>(b)] = true; };
        if (rig)
        {
            if (m_rig.page == 0) for (const auto& s : rig->sockets) mark(s.bone);
            if (m_rig.page == 1) for (const auto& b : rig->bodies) mark(b.bone);
            if (m_rig.page == 2 && m_rig.item >= 0 && static_cast<usize>(m_rig.item) < rig->groups.size()) for (const std::string& b : rig->groups[static_cast<usize>(m_rig.item)].bones) mark(b);
        }
        if (m_rig.page == 3 && mesh) for (const auto& [joint, ball] : mesh->jointBounds) if (joint < marked.size()) marked[joint] = true;
        drawBoneTree(*skel, [&](i32 b) { return marked[static_cast<usize>(b)] ? "* " + skel->bones[static_cast<usize>(b)].name : skel->bones[static_cast<usize>(b)].name; }, 150.0f);
        if (m_selectedBone >= static_cast<i32>(skel->bones.size())) m_selectedBone = -1;
        const std::string bone = m_selectedBone >= 0 ? skel->bones[static_cast<usize>(m_selectedBone)].name : "";
        m_ui.textDim(bone.empty() ? std::string("Click a bone here or in the viewport.") : std::format("Bone: {}", bone));
        if (!bone.empty())  // T22.3
        {
            const auto is = [&](const content::RigChain& c) { return c.bone == bone; };
            const auto has = rig ? std::find_if(rig->chains.begin(), rig->chains.end(), is) : std::vector<content::RigChain>::const_iterator{};
            i32 length = rig && has != rig->chains.end() ? static_cast<i32>(has->length) : 0;
            if (const i32 was = length; m_ui.dragInt("Handle Bends##rig", length, 0.05f, 0, 32) && length != was)
                if (content::RigAsset* r = editRig())
                {
                    if (length == 1) length = was < 2 ? 2 : 0;
                    std::erase_if(r->chains, is);
                    if (length) r->chains.push_back({ bone, static_cast<u32>(length) });
                    m_assets->rigChanged(m_rig.skeleton);
                    rig = m_assets->rig(m_rig.skeleton);
                }
            m_ui.tooltip("For the Animation tab: pulling this bone bends this many bones up to it together, like a tail, an ear or a wing. 0: no handle of its own. Hands, feet, hips, chest and head have theirs already.");
        }
        m_ui.spacing();
        if (m_rig.page == 0) drawRigSockets(*skel, e, bone);
        else if (m_rig.page == 1) drawRigBodies(*skel, mesh, bone);
        else if (m_rig.page == 2) drawRigGroups(*skel, bone);
        else drawRigWeights(*skel, e, mesh, bone);
    }

    void EditorApp::drawRigSockets(const content::SkeletonAsset& skel, EntityId e, const std::string& bone)
    {
        const f32 whole = m_ui.availableWidth();
        if (!bone.empty() && m_ui.button(std::format("New Socket on {}##newSocket", bone), { whole, 0 }))
            if (content::RigAsset* r = editRig())
            {
                std::string name = bone + " Socket";
                for (u32 n = 2; r->socket(name) || skel.findBone(name) >= 0; ++n) name = std::format("{} Socket {}", bone, n);
                r->sockets.push_back({ name, bone, {}, {} });
                m_rig.item = static_cast<i32>(r->sockets.size()) - 1;
                m_assets->rigChanged(m_rig.skeleton);
            }
        const content::RigAsset* rig = m_assets->rig(m_rig.skeleton);
        if (!rig || rig->sockets.empty()) { m_ui.textWrapped("A socket is a place on a bone with a name, like a scabbard or the palm of a hand. \"Attach to Bone\" takes it in place of a bone.", m_ui.style().textDim); return; }
        for (usize i = 0; i < rig->sockets.size(); ++i)
            if (m_ui.selectable(std::format("{}   ({})##socket{}", rig->sockets[i].name, rig->sockets[i].bone, i), m_rig.item == static_cast<i32>(i))) { m_rig.item = static_cast<i32>(i); m_selectedBone = skel.findBone(rig->sockets[i].bone); }
        if (m_rig.item < 0 || static_cast<usize>(m_rig.item) >= rig->sockets.size()) return;
        m_ui.separator();
        content::RigSocket s = rig->sockets[static_cast<usize>(m_rig.item)];
        const std::string was = s.name;
        bool changed = false;
        if (std::string name = s.name; m_ui.inputText("Name##socketName", name) && !name.empty() && name != was)
        {
            if (rig->socket(name) || skel.findBone(name) >= 0) notify(std::format("There is a socket or bone '{}' already", name));
            else { s.name = name; changed = true; }
        }
        changed |= m_ui.dragFloat3("Position (m)##socketPosition", s.position, 0.002f);
        changed |= m_ui.dragFloat3("Rotation (deg)##socketRotation", s.rotation, 0.5f);
        if (!bone.empty() && bone != s.bone && m_ui.button(std::format("Move to {}, Same Place##socketBone", bone), { whole, 0 }))
        {
            const auto& pose = m_scene.registry().get<SkinnedMeshComponent>(e).boneModelMatrices;
            const i32 from = skel.findBone(s.bone);
            if (from >= 0 && static_cast<usize>(from) < pose.size() && static_cast<usize>(m_selectedBone) < pose.size())
            {
                const Mat4 at = Mat4::trs(s.position, Quat::fromEulerDegrees(s.rotation), { 1, 1, 1 }) * pose[static_cast<usize>(from)] * pose[static_cast<usize>(m_selectedBone)].inverse();
                s.position = at.getTranslation();
                s.rotation = world::rotationOf(at).toEulerDegrees();
            }
            s.bone  = bone;
            changed = true;
        }
        if (changed)
            if (content::RigAsset* r = editRig()) { r->sockets[static_cast<usize>(m_rig.item)] = s; m_assets->rigChanged(m_rig.skeleton); }
        if (s.name != was)  // what hangs in it stays there
        {
            bool any = false;
            m_scene.registry().each<AttachToBoneComponent>([&](EntityId, AttachToBoneComponent& a) { any |= a.bone == was; });
            if (any) beginEdit("Rename Socket");
            m_scene.registry().each<AttachToBoneComponent>([&](EntityId, AttachToBoneComponent& a) { if (a.bone == was) a.bone = s.name; });
        }

        // What hangs on this character, to be put here.
        const EntityId who = world::characterOf(m_scene, e);
        std::vector<EntityId> hanging, todo{ who };
        for (usize i = 0; i < todo.size(); ++i)
        {
            if (m_scene.registry().has<AttachToBoneComponent>(todo[i])) hanging.push_back(todo[i]);
            for (const EntityId c : m_scene.childrenOf(todo[i])) todo.push_back(c);
        }
        for (const EntityId h : hanging)
        {
            auto& a = m_scene.registry().get<AttachToBoneComponent>(h);
            m_ui.pushId(m_scene.uuid(h));
            if (a.bone == s.name) m_ui.textf("{} hangs here", m_scene.name(h));
            else if (m_ui.button(std::format("Put {} Here", m_scene.name(h)), { whole, 0 }))
            {
                beginEdit("Put in Socket");
                a.bone = s.name;
                a.offset = a.rotation = {};
            }
            m_ui.popId();
        }
        const content::MeshAsset* chosen = m_assets->mesh(m_selectedAsset);
        if (m_ui.button(chosen ? std::format("Hang {} Here##hang", chosen->name) : std::string("Hang a New Entity Here##hang"), { whole, 0 }))
        {
            beginEdit("Hang in Socket");
            const EntityId parent = m_scene.isValid(m_scene.parentOf(e)) ? m_scene.parentOf(e) : e;
            const EntityId n = chosen ? createPrimitive(chosen->name, m_selectedAsset, 0, parent) : m_scene.createEntity("In " + s.name, parent);
            m_scene.transform(n).position = {};
            auto& a = m_scene.registry().emplace<AttachToBoneComponent>(n);
            a.bone = s.name;
            notify(std::format("{} hangs in {}", m_scene.name(n), s.name));
        }
        m_ui.tooltip("The mesh that is selected in the Content Browser, or an empty entity.");
        if (m_ui.button("Remove Socket", { whole, 0 }))
            if (content::RigAsset* r = editRig()) { r->sockets.erase(r->sockets.begin() + m_rig.item); m_rig.item = -1; m_assets->rigChanged(m_rig.skeleton); }
    }

    // T23.4: how the bodies hang together, and a way to try it without a game.
    void EditorApp::drawRigJoint(const content::SkeletonAsset& skel, const std::string& bone)
    {
        const f32 whole = m_ui.availableWidth(), third = (whole - 2.0f * m_ui.style().itemSpacing) / 3.0f;
        const EntityId who = characterOf(m_scene, rigEntity());
        const anim::RagdollModel* model = anim::ragdollModel(m_scene, *m_assets, who);
        if (!model || model->bodies.empty()) return;
        const auto attempt = [&](anim::RagdollTrial what) {
            if (!m_playing) { anim::tryRagdoll(who, what); return; }
            if (what == anim::RagdollTrial::Fall) (void)anim::fallDown(m_scene, who);
            if (what == anim::RagdollTrial::StandUp) (void)anim::standUp(m_scene, who); };
        if (m_ui.button("Push##doll", { third, 0 })) attempt(anim::RagdollTrial::Push);
        m_ui.tooltip("A blow against its shoulder. The body gives way and comes back to its animation.");
        m_ui.sameLine();
        if (m_ui.button("Let It Fall##doll", { third, 0 })) attempt(anim::RagdollTrial::Fall);
        m_ui.tooltip("The body falls on what is there. Nothing in the scene changes.");
        m_ui.sameLine();
        if (m_ui.button("Stand Up##doll", { third, 0 })) attempt(anim::RagdollTrial::StandUp);
        m_ui.textWrapped(std::format("{} parts, {:.0f} kg. In a game a Ragdoll component does this.", model->bodies.size(), model->mass), m_ui.style().textDim);
        if (m_selectedBone < 0 || static_cast<usize>(m_selectedBone) >= model->bodyOf.size()) return;
        const i32 at = model->bodyOf[static_cast<usize>(m_selectedBone)];
        if (at <= 0 || model->bodies[static_cast<usize>(at)].bone != m_selectedBone) { m_ui.textDim(at < 0 ? "This bone stays with the animation." : at == 0 && model->bodies[0].bone == m_selectedBone ? "All others hang on this one." : "This bone moves with the part above it."); return; }
        const anim::RagdollBody& b = model->bodies[static_cast<usize>(at)];
        const content::RigAsset* rig = m_assets->rig(m_rig.skeleton);
        const content::RigJoint* own = nullptr;
        if (rig) for (const content::RigJoint& j : rig->joints) if (j.bone == bone) own = &j;
        Vec3 range = b.range * kRadToDeg;
        const Vec3 was = range;
        bool changed = m_ui.dragFloat3("Turns (deg)##jointRange", range, 0.2f);
        m_ui.tooltip("How far it turns to each side of the middle: the way it turns most, the second, the least. The arcs in the viewport show them. Automatic: what the clips of this skeleton do, and a little more.");
        const auto put = [&](const std::string& name, const Vec3& r) {
            content::RigAsset* e = editRig();
            if (!e) return;
            std::erase_if(e->joints, [&](const content::RigJoint& x) { return x.bone == name; });
            if (r.x >= 0.0f || r.y >= 0.0f || r.z >= 0.0f) e->joints.push_back({ name, r });
            m_assets->rigChanged(m_rig.skeleton); };
        if (changed)
        {
            Vec3 set = own ? own->range : Vec3{ -1, -1, -1 };
            for (i32 a = 0; a < 3; ++a) if (range[a] != was[a]) set[a] = std::clamp(range[a], 0.3f, 150.0f);
            put(bone, set);
        }
        else if (own)
        {
            const Vec3 r = own->range;
            const std::vector<i32> mirror = content::mirrorBones(skel);
            const i32 other = mirror[static_cast<usize>(m_selectedBone)];
            if (m_ui.button("Automatic Joint", { other != m_selectedBone ? (whole - m_ui.style().itemSpacing) * 0.5f : whole, 0 })) put(bone, { -1, -1, -1 });
            else if (other != m_selectedBone) { m_ui.sameLine(); if (m_ui.button("Joint on the Other Side", { (whole - m_ui.style().itemSpacing) * 0.5f, 0 })) put(skel.bones[static_cast<usize>(other)].name, r); }
        }
        m_ui.spacing();
    }

    void EditorApp::drawRigBodies(const content::SkeletonAsset& skel, const content::MeshAsset* mesh, const std::string& bone)
    {
        const f32 whole = m_ui.availableWidth(), half = (whole - m_ui.style().itemSpacing) * 0.5f;
        const content::RigAsset* rig = m_assets->rig(m_rig.skeleton);
        const auto& all = mesh && !mesh->cpuSkinWeights.empty() ? content::bodiesOf(*m_assets, *mesh, m_rig.skeleton, 0.80f) : std::vector<world::BodyCapsule>{};
        m_ui.textWrapped(std::format("{} bodies: grey ones come from the skin, orange ones are made by hand. Blows, cloth and dynamic bones meet them.", all.size()), m_ui.style().textDim);
        drawRigJoint(skel, bone);
        if (bone.empty()) return;
        const content::RigBody* own = rig ? rig->body(bone) : nullptr;
        const auto automatic = std::find_if(all.begin(), all.end(), [&](const world::BodyCapsule& c) { return c.joint == static_cast<u32>(m_selectedBone); });
        const auto put = [&](content::RigBody b) {
            content::RigAsset* r = editRig();
            if (!r) return;
            std::erase_if(r->bodies, [&](const content::RigBody& x) { return x.bone == b.bone; });
            r->bodies.push_back(std::move(b));
            m_assets->rigChanged(m_rig.skeleton);
        };
        if (!own)
        {
            m_ui.text(automatic != all.end() ? "Automatic, from the skin" : "No body: too little skin moves with this bone");
            if (m_ui.button("Make by Hand", { half, 0 }))
            {
                content::RigBody b{ bone, {}, { 0, 0.1f, 0 }, 0.05f };
                if (automatic != all.end())
                {
                    const Mat4& toBone = skel.bones[static_cast<usize>(m_selectedBone)].inverseBindMatrix;
                    b = { bone, toBone.transformPoint(automatic->a), toBone.transformPoint(automatic->b), automatic->radius };
                }
                put(b);
            }
            m_ui.sameLine();
            if (m_ui.button("No Body", { half, 0 })) put({ bone, {}, {}, 0.0f });
            return;
        }
        content::RigBody b = *own;
        if (b.radius <= 0.0f) m_ui.text("This bone has no body");
        else
        {
            bool changed = m_ui.dragFloat3("From (m)##bodyFrom", b.from, 0.002f);
            changed |= m_ui.dragFloat3("To (m)##bodyTo", b.to, 0.002f);
            changed |= m_ui.dragFloat("Radius (m)##bodyRadius", b.radius, 0.001f, 0.002f, 5.0f);
            if (changed) put(b);
            bool end = m_rig.end;
            if (m_ui.checkbox("Move the Other End", end)) m_rig.end = end;
            m_ui.tooltip("Which end the arrows in the viewport move. Scaling changes the radius.");
            if (const std::vector<i32> mirror = content::mirrorBones(skel); mirror[static_cast<usize>(m_selectedBone)] != m_selectedBone && m_ui.button("Same on the Other Side", { whole, 0 }))
            {
                const usize other = static_cast<usize>(mirror[static_cast<usize>(m_selectedBone)]);
                const Mat4 rest = skel.bones[static_cast<usize>(m_selectedBone)].inverseBindMatrix.inverse();
                const auto across = [&](const Vec3& p) { Vec3 q = rest.transformPoint(p); q.x = -q.x; return skel.bones[other].inverseBindMatrix.transformPoint(q); };
                put({ skel.bones[other].name, across(b.from), across(b.to), b.radius });
            }
        }
        if (m_ui.button("Automatic Again", { whole, 0 }))
            if (content::RigAsset* r = editRig()) { std::erase_if(r->bodies, [&](const content::RigBody& x) { return x.bone == bone; }); m_assets->rigChanged(m_rig.skeleton); }
    }

    void EditorApp::drawRigGroups(const content::SkeletonAsset& skel, const std::string& bone)
    {
        const f32 whole = m_ui.availableWidth(), half = (whole - m_ui.style().itemSpacing) * 0.5f;
        if (m_ui.button("New Group", { whole, 0 }))
            if (content::RigAsset* r = editRig())
            {
                std::string name = "Group";
                for (u32 n = 2; r->group(name); ++n) name = std::format("Group {}", n);
                r->groups.push_back({ name, {} });
                m_rig.item = static_cast<i32>(r->groups.size()) - 1;
                m_assets->rigChanged(m_rig.skeleton);
            }
        const content::RigAsset* rig = m_assets->rig(m_rig.skeleton);
        if (!rig || rig->groups.empty()) { m_ui.textWrapped("A group is a list of bones with a name. Animation layers play on it (part), and equipment can hide what it moves.", m_ui.style().textDim); return; }
        for (usize i = 0; i < rig->groups.size(); ++i)
            if (m_ui.selectable(std::format("{}   {} bones##group{}", rig->groups[i].name, rig->groups[i].bones.size(), i), m_rig.item == static_cast<i32>(i))) m_rig.item = static_cast<i32>(i);
        if (m_rig.item < 0 || static_cast<usize>(m_rig.item) >= rig->groups.size()) return;
        m_ui.separator();
        content::RigGroup g = rig->groups[static_cast<usize>(m_rig.item)];
        bool changed = false;
        if (std::string name = g.name; m_ui.inputText("Name##groupName", name) && !name.empty() && name != g.name)
        {
            if (rig->group(name)) notify(std::format("There is a group '{}' already", name));
            else { g.name = name; changed = true; }
        }
        const auto add = [&](i32 b) { const std::string& n = skel.bones[static_cast<usize>(b)].name; if (std::find(g.bones.begin(), g.bones.end(), n) == g.bones.end()) { g.bones.push_back(n); changed = true; } };
        const auto below = [&](i32 b, i32 top) { for (; b >= 0; b = skel.bones[static_cast<usize>(b)].parentIndex) if (b == top) return true; return false; };
        if (!bone.empty())
        {
            const bool in = std::find(g.bones.begin(), g.bones.end(), bone) != g.bones.end();
            if (m_ui.button(in ? "Take Bone Out" : "Add Bone", { half, 0 })) { if (in) { std::erase(g.bones, bone); changed = true; } else add(m_selectedBone); }
            m_ui.sameLine();
            if (m_ui.button(in ? "Out with All Below" : "Add with All Below", { half, 0 }))
                for (i32 b = 0; b < static_cast<i32>(skel.bones.size()); ++b) if (below(b, m_selectedBone)) { if (!in) add(b); else changed |= std::erase(g.bones, skel.bones[static_cast<usize>(b)].name) != 0; }
        }
        std::string list;
        for (const std::string& b : g.bones) list += (list.empty() ? "" : ", ") + b;
        if (!list.empty()) m_ui.textWrapped(list, m_ui.style().textDim);
        if (changed) if (content::RigAsset* r = editRig()) { r->groups[static_cast<usize>(m_rig.item)] = g; m_assets->rigChanged(m_rig.skeleton); }
        if (m_ui.button("Remove Group", { whole, 0 }))
            if (content::RigAsset* r = editRig()) { r->groups.erase(r->groups.begin() + m_rig.item); m_rig.item = -1; m_assets->rigChanged(m_rig.skeleton); }
    }

    // ---- weights --------------------------------------------------------------------------------------------------------
    // What the mesh has now, as the rig's difference from the model.
    void EditorApp::keepWeights(u64 meshId)
    {
        const content::MeshAsset* mesh = m_assets->mesh(meshId);
        const content::SkeletonAsset* skel = m_assets->skeleton(m_rig.skeleton);
        content::RigAsset* r = mesh && skel ? editRig() : nullptr;
        if (!r) return;
        content::RigWeights d = content::weightDifference(mesh->path, *skel, mesh->cpuVertices, m_assets->madeWeights(meshId), mesh->cpuSkinWeights);
        std::erase_if(r->weights, [&](const content::RigWeights& w) { return w.mesh == mesh->path; });
        if (!d.points.empty()) r->weights.push_back(std::move(d));
        m_assets->rigChanged(m_rig.skeleton);
    }

    void EditorApp::stopWeightPaint()
    {
        if (!m_rig.painting) return;
        m_rig.painting = false;
        if (const content::MeshAsset* m = m_assets->mesh(m_rig.surfaceMesh); m && m_rig.stroked)  // bounds, bodies, fur and rays follow now
            (void)m_assets->setSkinWeights(m_rig.surfaceMesh, std::vector<content::SkinWeight>(m->cpuSkinWeights));
        m_rig.stroked = false;
    }

    void EditorApp::drawRigWeights(const content::SkeletonAsset& skel, EntityId e, const content::MeshAsset* mesh, const std::string& bone)
    {
        const f32 whole = m_ui.availableWidth();
        if (!mesh || mesh->cpuSkinWeights.empty() || mesh->cpuVertices.empty()) { m_ui.text("This entity has no skinned mesh of its own."); return; }
        if (mesh->path.starts_with("derived://")) return;
        const content::RigAsset* rig = m_assets->rig(m_rig.skeleton);
        usize fixed = 0;
        if (rig) for (const auto& w : rig->weights) if (w.mesh == mesh->path) fixed = w.points.size();
        m_ui.textf("{}   {} vertices", mesh->name, mesh->cpuVertices.size());
        m_ui.textDim(std::format("{} places corrected", fixed));
        if (m_ui.button(m_rig.painting ? "Stop Painting##paintWeights" : "Paint Weights##paintWeights", { whole, 0 }))
        {
            if (m_rig.painting) stopWeightPaint();
            else { m_rig.painting = true; m_rig.paintEntity = e; if (m_playing) notify("Weights stay when the game stops"); }
        }
        m_ui.tooltip("Drag over the skin in the viewport. Red follows the chosen bone, blue does not. What the bone loses goes to the others.");
        if (m_rig.painting)
        {
            static const std::vector<std::string> kinds{ "Weight of the Bone", "Smooth", "From Another Skin", "The Model's Own" };
            m_ui.combo("Brush##brushKind", m_rig.brushKind, kinds);
            m_ui.tooltip("Smooth goes towards the skin around it and takes sharp folds away. From Another Skin copies what is chosen below, only where you paint.");
            m_rig.brush.smooth = m_rig.brushKind == 1;
            m_ui.checkbox("Both Sides", m_rig.brush.mirrored);
            m_ui.tooltip("Does the same on the other side of the model, with the bone of that side.");
            m_ui.dragFloat("Brush Radius (m)##weightRadius", m_rig.brush.radius, 0.001f, 0.004f, 2.0f);
            if (m_rig.brushKind == 0) m_ui.dragFloat("Weight##weightValue", m_rig.brush.value, 0.01f, 0.0f, 1.0f);
            m_ui.dragFloat("Strength##weightStrength", m_rig.brush.strength, 0.01f, 0.02f, 1.0f);
            if (bone.empty() && m_rig.brushKind == 0) m_ui.textWrapped("Choose the bone to paint for.", m_ui.style().accent);
        }

        // From another skin of the same character: the usual way to make a garment follow the body.
        const std::vector<EntityId> others = otherSkins(e);
        std::vector<std::string> names;
        for (const EntityId o : others) names.push_back(m_scene.name(o));
        m_ui.spacing();
        const auto change = [&](std::vector<content::SkinWeight> w) { (void)editRig(); (void)m_assets->setSkinWeights(mesh->id, w); keepWeights(mesh->id); };
        if (!others.empty())
        {
            m_rig.copyFrom = std::clamp(m_rig.copyFrom, 0, static_cast<i32>(others.size()) - 1);
            m_ui.combo("Copy From##copyFrom", m_rig.copyFrom, names);
            m_ui.dragFloat("Within (m)##copyReach", m_rig.copyReach, 0.002f, 0.005f, 1.0f);
            if (m_ui.button("Copy Weights", { whole, 0 }))
            {
                std::vector<content::SkinWeight> w = mesh->cpuSkinWeights;
                const u32 n = copiedWeights(e, *mesh, w);
                if (n) change(std::move(w));
                notify(std::format("{} places got their weights from {}", n, names[static_cast<usize>(m_rig.copyFrom)]));
            }
            m_ui.tooltip("Every place takes the weights of the nearest skin of the other mesh, as they are at rest. To repair only a part, use the brush From Another Skin.");
        }
        if (fixed && m_ui.button("Back to the Model's Weights", { whole, 0 })) { const auto made = m_assets->madeWeights(mesh->id); change({ made.begin(), made.end() }); }
        (void)skel;
    }

    std::vector<EntityId> EditorApp::otherSkins(EntityId e) const
    {
        std::vector<EntityId> out, todo{ world::characterOf(m_scene, e) };
        for (usize i = 0; i < todo.size(); ++i)
        {
            const auto* s  = m_scene.registry().tryGet<SkinnedMeshComponent>(todo[i]);
            const auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(todo[i]);
            const content::MeshAsset* m = s && mr && todo[i] != e && s->skeleton.id == m_rig.skeleton ? m_assets->mesh(mr->mesh.id) : nullptr;
            if (m && !m->cpuSkinWeights.empty()) out.push_back(todo[i]);
            for (const EntityId c : m_scene.childrenOf(todo[i])) todo.push_back(c);
        }
        return out;
    }

    u32 EditorApp::copiedWeights(EntityId e, const content::MeshAsset& mesh, std::vector<content::SkinWeight>& weights) const
    {
        const std::vector<EntityId> others = otherSkins(e);
        if (static_cast<usize>(m_rig.copyFrom) >= others.size()) return 0;
        const content::MeshAsset* from = m_assets->mesh(m_scene.registry().get<MeshRendererComponent>(others[static_cast<usize>(m_rig.copyFrom)]).mesh.id);
        return content::copyWeights(from->cpuVertices, from->cpuIndices, from->cpuSkinWeights, mesh.cpuVertices, weights, m_rig.copyReach);
    }

    bool EditorApp::paintWeights(u32 viewport, bool hovered)
    {
        if (!m_rig.painting) return false;
        const EntityId e = rigEntity();
        auto* sk = m_scene.isValid(e) ? m_scene.registry().tryGet<SkinnedMeshComponent>(e) : nullptr;
        auto* mr = sk ? m_scene.registry().tryGet<MeshRendererComponent>(e) : nullptr;
        const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr;
        const content::SkeletonAsset* skel = sk ? m_assets->skeleton(sk->skeleton.id) : nullptr;
        if (!mesh || !skel || e != m_rig.paintEntity || m_rightTab != kRigTab || mesh->cpuSkinWeights.empty()) { stopWeightPaint(); return false; }
        const std::span<const u32> indices = std::span(mesh->cpuIndices).first(mesh->lods.empty() ? mesh->cpuIndices.size() : (std::min)(mesh->cpuIndices.size(), static_cast<usize>(mesh->lods[0].indexCount)));
        if (m_rig.surfaceMesh != mesh->id || m_rig.surface.placeOf.size() != mesh->cpuVertices.size())
        {
            m_rig.surface     = content::weightSurface(mesh->cpuVertices, indices);
            m_rig.surfaceMesh = mesh->id;
            m_rig.rest.clear();
            for (const content::Vertex& v : mesh->cpuVertices) m_rig.rest.push_back(v.position);
            m_rig.mirror      = content::mirrorBones(*skel);
            f32 same = 0.0f;  // which way round its triangles are
            for (usize t = 0; t + 2 < indices.size(); t += 3)
            {
                const content::Vertex &a = mesh->cpuVertices[indices[t]], &b = mesh->cpuVertices[indices[t + 1]], &c = mesh->cpuVertices[indices[t + 2]];
                same += Vec3::dot(Vec3::cross(b.position - a.position, c.position - a.position), a.normal);
            }
            m_rig.facing = same < 0.0f ? -1.0f : 1.0f;
        }
        const std::vector<Vec3> pose = world::clothPose(*mesh, sk->skinMatrices, m_scene.transform(e).world, &m_jobs);
        const EditorCamera& cam = m_viewports[viewport].camera;
        const Vec3 eye = cam.position.toFloat();
        const u32 bone = static_cast<u32>((std::max)(m_selectedBone, 0));
        const bool onTop = m_scene.registry().has<FurComponent>(e);  // it would hide the skin
        for (usize t = 0; t + 2 < indices.size(); t += 3)
        {
            const Vec3 &a = pose[indices[t]], &b = pose[indices[t + 1]], &c = pose[indices[t + 2]];
            if (m_selectedBone < 0 || Vec3::dot(Vec3::cross(b - a, c - a), a - eye) * m_rig.facing > 0.0f) continue;
            const f32 w = (weightOf(mesh->cpuSkinWeights[indices[t]], bone) + weightOf(mesh->cpuSkinWeights[indices[t + 1]], bone) + weightOf(mesh->cpuSkinWeights[indices[t + 2]], bone)) / 3.0f;
            if (w < 0.004f) continue;
            const Vec3 up = (eye - a).normalized() * 0.002f;
            const u32 color = weightColor(w);
            m_brushOverlay.line(a + up, b + up, color, onTop);
            m_brushOverlay.line(b + up, c + up, color, onTop);
        }

        const platform::InputState& in = m_window->input();
        if (in.mouseReleased[0] && m_rig.stroke) { keepWeights(mesh->id); m_rig.stroke = false; }
        Vec3 from{}, along{}, hit{};
        u32 on = 0;
        if (!hovered || m_flying || !screenRay(viewport, in.mouseX, in.mouseY, from, along) || !world::raycastCloth(pose, indices, from, along, hit, &m_jobs, &on)) return hovered || m_rig.stroke;  // beside the skin: still the brush's, not a choice of another entity
        m_brushOverlay.circle(hit, cam.right(), cam.up(), m_rig.brush.radius, m_rig.brushKind != 0 ? rgba(230, 230, 230) : weightColor(m_rig.brush.value), true, 32);
        if (in.mousePressed[0] && !in.alt && (m_rig.brushKind != 0 || m_selectedBone >= 0))
        {
            (void)editRig();
            m_rig.stroke = true;
            m_rig.towards.clear();
            if (m_rig.brushKind == 2) { m_rig.towards = mesh->cpuSkinWeights; (void)copiedWeights(e, *mesh, m_rig.towards); }
            if (m_rig.brushKind == 3) { const auto made = m_assets->madeWeights(mesh->id); m_rig.towards.assign(made.begin(), made.end()); }
        }
        if (in.mouseDown[0] && m_rig.stroke)
        {
            content::WeightBrush brush = m_rig.brush;
            brush.bone      = m_selectedBone;
            brush.towards   = m_rig.towards;
            brush.strength *= (std::min)(m_dt * 20.0f, 1.0f);
            std::vector<content::SkinWeight> w = mesh->cpuSkinWeights;
            // The same spot on the skin at rest: there it keeps still while it is painted.
            const u32 *c = &indices[static_cast<usize>(on) * 3];
            const Vec3 u = pose[c[1]] - pose[c[0]], v = pose[c[2]] - pose[c[0]], q = hit - pose[c[0]], n = Vec3::cross(u, v);
            const f32 area = (std::max)(n.lengthSq(), 1e-20f), b1 = Vec3::dot(Vec3::cross(q, v), n) / area, b2 = Vec3::dot(Vec3::cross(u, q), n) / area;
            const Vec3 at = m_rig.rest[c[0]] * (1.0f - b1 - b2) + m_rig.rest[c[1]] * b1 + m_rig.rest[c[2]] * b2;
            brush.radius /= (std::max)(m_scene.transform(e).world.transformVector({ 0, 1, 0 }).length(), 1e-4f);
            if (content::brushWeights(m_rig.surface, *skel, m_rig.mirror, m_rig.rest, at, brush, w)) { (void)m_assets->setSkinWeights(mesh->id, w, false); m_rig.stroked = true; }
            else if (in.mousePressed[0] && m_rig.brushKind == 2) notify("Nothing to copy here: the other skin is further away than Within (m), or the weights are the same");
        }
        return true;
    }

    // ---- in the viewport --------------------------------------------------------------------------------------------------
    bool EditorApp::rigHandle(Mat4& world)
    {
        if (clipEditing()) return clipHandle(world);  // T22.2
        if (m_rightTab != kRigTab || m_rig.painting) return false;
        const EntityId e = rigEntity();
        const auto* sk = m_scene.isValid(e) ? m_scene.registry().tryGet<SkinnedMeshComponent>(e) : nullptr;
        const content::SkeletonAsset* skel = sk ? m_assets->skeleton(sk->skeleton.id) : nullptr;
        const content::RigAsset* rig = sk ? m_assets->rig(sk->skeleton.id) : nullptr;
        if (!skel || !rig) return false;
        const auto boneWorld = [&](i32 b) { return sk->boneModelMatrices[static_cast<usize>(b)] * m_scene.transform(e).world; };
        if (m_rig.page == 0 && m_rig.item >= 0 && static_cast<usize>(m_rig.item) < rig->sockets.size())
        {
            const content::RigPlace p = content::findPlace(*skel, rig, rig->sockets[static_cast<usize>(m_rig.item)].name);
            if (p.bone < 0 || static_cast<usize>(p.bone) >= sk->boneModelMatrices.size()) return false;
            world = p.offset * boneWorld(p.bone);
            return true;
        }
        if (m_rig.page == 1 && m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < (std::min)(skel->bones.size(), sk->boneModelMatrices.size()))
            if (const content::RigBody* b = rig->body(skel->bones[static_cast<usize>(m_selectedBone)].name); b && b->radius > 0.0f)
            {
                world = Mat4::translation(m_rig.end ? b->to : b->from) * boneWorld(m_selectedBone);
                return true;
            }
        return false;
    }

    void EditorApp::moveRigHandle(const Mat4& world, f32 scale)
    {
        if (clipEditing()) { moveClipHandle(world); return; }  // T22.2
        const EntityId e = rigEntity();
        const auto& sk = m_scene.registry().get<SkinnedMeshComponent>(e);
        content::RigAsset* rig = editRig();
        const content::SkeletonAsset* skel = m_assets->skeleton(m_rig.skeleton);
        if (!rig || !skel) return;
        const auto toBone = [&](i32 b) { return world * (sk.boneModelMatrices[static_cast<usize>(b)] * m_scene.transform(e).world).inverse(); };
        if (m_rig.page == 0)
        {
            content::RigSocket& s = rig->sockets[static_cast<usize>(m_rig.item)];
            const Mat4 m = toBone(skel->findBone(s.bone));
            s.position = m.getTranslation();
            if (m_gizmoMode == GizmoMode::Rotate) s.rotation = world::rotationOf(m).toEulerDegrees();
        }
        else
        {
            for (content::RigBody& b : rig->bodies)
            {
                if (b.bone != skel->bones[static_cast<usize>(m_selectedBone)].name) continue;
                if (m_gizmoMode == GizmoMode::Scale) b.radius = std::clamp(m_rig.startRadius * scale, 0.002f, 5.0f);
                else (m_rig.end ? b.to : b.from) = toBone(m_selectedBone).getTranslation();
            }
        }
        m_assets->rigChanged(m_rig.skeleton);
    }

    bool EditorApp::pickBone(u32 viewport, bool hovered)
    {
        if ((m_rightTab != kRigTab && !clipEditing()) || m_rig.painting || !hovered || m_flying) return false;
        const platform::InputState& in = m_window->input();
        if (in.mouseReleased[0] && m_rig.under >= 0)  // clicked, not pulled: the joint below the gizmo was meant
        {
            if ((Vec2{ in.mouseX, in.mouseY } - m_rig.pressed).length() < 3.0f) m_selectedBone = m_rig.under;
            m_rig.under = -1;
            return true;
        }
        if (!in.mousePressed[0] || in.alt) return false;
        const bool onGizmo = m_gizmoHoverAxis >= 0 || m_gizmoDragAxis >= 0;
        m_rig.under = -1;
        const EntityId e = rigEntity();
        const auto* sk = m_scene.isValid(e) ? m_scene.registry().tryGet<SkinnedMeshComponent>(e) : nullptr;
        if (!sk) return false;
        f32 best = 12.0f * m_ui.style().scale;
        i32 found = -1;
        for (usize i = 0; i < sk->boneModelMatrices.size(); ++i)
        {
            Vec2 at{};
            if (!worldToScreen(viewport, (sk->boneModelMatrices[i] * m_scene.transform(e).world).getTranslation(), at)) continue;
            const f32 reach = clipEditing() && clipControl(static_cast<i32>(i)) ? 0.5f : 1.0f;  // T22.3: a handle is bigger than a joint
            if (const f32 d = (at - Vec2{ in.mouseX, in.mouseY }).length() * reach; d < best) { best = d; found = static_cast<i32>(i); }
        }
        if (found < 0 && !onGizmo && clipEditing()) { m_selectedBone = -1; return true; }  // T22.2: posing goes on; other things are chosen in the Outliner
        if (found < 0) return false;
        if (onGizmo) { m_rig.under = found; m_rig.pressed = { in.mouseX, in.mouseY }; return false; }
        m_selectedBone = found;
        return true;
    }

    void EditorApp::drawRigOverlay()
    {
        drawClipOverlay();  // T22.2
        if (m_rightTab != kRigTab) return;
        const EntityId e = rigEntity();
        const auto* sk = m_scene.isValid(e) ? m_scene.registry().tryGet<SkinnedMeshComponent>(e) : nullptr;
        const content::SkeletonAsset* skel = sk ? m_assets->skeleton(sk->skeleton.id) : nullptr;
        if (!skel || sk->boneModelMatrices.size() < skel->bones.size()) return;
        const Mat4& W = m_scene.transform(e).world;
        const content::RigAsset* rig = m_assets->rig(sk->skeleton.id);
        const EditorCamera& cam = m_viewports[m_activeViewport].camera;
        const auto at = [&](usize b) { return (sk->boneModelMatrices[b] * W).getTranslation(); };
        const u32 chosen = rgba(255, 170, 60);
        std::vector<bool> inGroup(skel->bones.size(), false);
        if (rig && m_rig.page == 2 && m_rig.item >= 0 && static_cast<usize>(m_rig.item) < rig->groups.size())
            for (const std::string& n : rig->groups[static_cast<usize>(m_rig.item)].bones) if (const i32 b = skel->findBone(n); b >= 0) inGroup[static_cast<usize>(b)] = true;
        for (usize i = 0; i < skel->bones.size(); ++i)
        {
            const u32 color = static_cast<i32>(i) == m_selectedBone ? chosen : inGroup[i] ? rgba(90, 230, 140) : rgba(150, 190, 255, m_rig.painting ? 70 : 170);
            if (const i32 p = skel->bones[i].parentIndex; p >= 0) m_overlay.line(at(static_cast<usize>(p)), at(i), color, true);
            const f32 size = (at(i) - cam.position.toFloat()).length() * (static_cast<i32>(i) == m_selectedBone ? 0.010f : 0.005f);
            m_overlay.circle(at(i), cam.right(), cam.up(), size, color, true, 8);
        }
        if (m_rig.page == 0 && rig)
            for (usize i = 0; i < rig->sockets.size(); ++i)
            {
                const content::RigPlace p = content::findPlace(*skel, rig, rig->sockets[i].name);
                if (p.bone < 0) continue;
                const Mat4 m = p.offset * sk->boneModelMatrices[static_cast<usize>(p.bone)] * W;
                const Vec3 o = m.getTranslation();
                const f32 size = m_rig.item == static_cast<i32>(i) ? 0.12f : 0.06f;
                m_overlay.line(at(static_cast<usize>(p.bone)), o, rgba(120, 120, 120), true);
                m_overlay.line(o, o + m.transformVector({ 1, 0, 0 }).normalized() * size, rgba(235, 80, 70), true);
                m_overlay.line(o, o + m.transformVector({ 0, 1, 0 }).normalized() * size, rgba(110, 220, 80), true);
                m_overlay.line(o, o + m.transformVector({ 0, 0, 1 }).normalized() * size, rgba(80, 140, 255), true);
            }
        const auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(e);
        const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr;
        if (m_rig.page == 1 && mesh && !mesh->cpuSkinWeights.empty())
        {
            const f32 scale = W.transformVector({ 0, 1, 0 }).length();
            for (const world::BodyCapsule& c : content::bodiesOf(*m_assets, *mesh, sk->skeleton.id, 0.80f))
            {
                if (c.joint >= sk->skinMatrices.size()) continue;
                const bool own = rig && rig->body(skel->bones[c.joint].name);
                const u32 color = static_cast<i32>(c.joint) == m_selectedBone ? rgba(255, 225, 90) : own ? rgba(255, 140, 50) : rgba(170, 175, 185, 150);
                const Mat4 J = sk->skinMatrices[c.joint] * W;
                const Vec3 a = J.transformPoint(c.a), b = J.transformPoint(c.b);
                const f32 r = c.radius * scale;
                Vec3 axis = b - a;
                axis = axis.lengthSq() > 1e-10f ? axis.normalized() : Vec3{ 0, 1, 0 };
                const Vec3 u = Vec3::cross(axis, std::abs(axis.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized(), v = Vec3::cross(axis, u);
                for (const Vec3& p : { a, b }) { m_overlay.circle(p, u, v, r, color, true, 20); m_overlay.circle(p, u, axis, r, color, true, 20); m_overlay.circle(p, v, axis, r, color, true, 20); }
                for (const Vec3& d : { u, -u, v, -v }) m_overlay.line(a + d * r, b + d * r, color, true);
            }
            // T23.4: the ways the joint of the chosen bone goes
            const anim::RagdollModel* model = anim::ragdollModel(m_scene, *m_assets, characterOf(m_scene, e));
            const i32 at_ = model && m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < model->bodyOf.size() ? model->bodyOf[static_cast<usize>(m_selectedBone)] : -1;
            if (at_ > 0 && model->bodies[static_cast<usize>(at_)].bone == m_selectedBone)
            {
                const anim::RagdollBody& b = model->bodies[static_cast<usize>(at_)];
                const usize parent = static_cast<usize>(model->bodies[static_cast<usize>(b.parent)].bone);
                const Quat frame = (rotationOf(W) * rotationOf(sk->boneModelMatrices[parent]) * b.middle).normalized();
                const Vec3 from = at(static_cast<usize>(m_selectedBone)), out = b.center.lengthSq() > 1e-8f ? b.center.normalized() : Vec3{ 0, 1, 0 };
                const f32 size = (std::max)(b.center.length() * 2.0f, 0.18f) * scale;
                const u32 colors[3] = { rgba(235, 80, 70), rgba(110, 220, 80), rgba(80, 140, 255) };
                for (i32 a = 0; a < 3; ++a)
                {
                    Vec3 x{};
                    x[a] = 1.0f;
                    x = b.axes.rotate(x);
                    Vec3 last{};
                    for (i32 k = -12; k <= 12; ++k)
                    {
                        const Vec3 p = from + frame.rotate(Quat::fromAxisAngle(x, b.range[a] * static_cast<f32>(k) / 12.0f).rotate(out)) * size;
                        if (k > -12) m_overlay.line(last, p, colors[a], true);
                        if (k == -12 || k == 12) m_overlay.line(from, p, colors[a], true);
                        last = p;
                    }
                }
            }
        }
    }
}
