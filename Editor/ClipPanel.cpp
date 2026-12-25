#include "EditorApp.h"
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/Retarget.h>
#include <Acheron/Content/Rig.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Combat.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>

// T22.2: the Animation tab. A clip is edited as a ClipSource (keys on whole frames); every change bakes it into the asset, so whatever plays it
// shows the change at once. The character in the viewport is posed through SkinnedMeshComponent::givenPose while the tab is open.

namespace acheron::editor
{
    using namespace world;
    using anim::KeyRef;
    using anim::KeySet;
    using anim::RowKind;
    using content::ClipSource;
    using content::KeyEase;
    using ecs::EntityId;
    using ui::Rect;
    using ui::rgba;

    namespace
    {
        constexpr usize kMostUndo = 64;
        const std::vector<std::string> kEases{ "Smooth", "Linear", "Flat", "Hold" };
        const std::vector<std::string> kSpeeds{ "0.1x", "0.25x", "0.5x", "1x", "2x" };
        constexpr f32 kSpeed[] = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f };

        std::vector<Mat4> modelOf(const content::SkeletonAsset& s, const anim::Pose& p) { std::vector<Mat4> m; anim::computeModelMatrices(s, p, m); return m; }

        // Frames between two numbers of the ruler, so that they are at least `apart` pixels from each other.
        i32 rulerStep(f32 pixels, f32 apart) { for (const i32 s : { 1, 2, 5, 10, 20, 50, 100, 200, 500 }) if (static_cast<f32>(s) * pixels >= apart) return s; return 1000; }

        void keyShape(ui::DrawList& dl, Vec2 at, f32 size, KeyEase ease, u32 color)
        {
            if (ease == KeyEase::Hold) { dl.rectFilled({ at.x - size * 0.75f, at.y - size * 0.75f, size * 1.5f, size * 1.5f }, color); return; }
            if (ease == KeyEase::Flat) { dl.circleFilled(at, size * 0.9f, color, 12); return; }
            const f32 w = ease == KeyEase::Linear ? size * 0.6f : size;
            dl.triangle({ at.x - w, at.y }, { at.x, at.y - size }, { at.x + w, at.y }, color);
            dl.triangle({ at.x - w, at.y }, { at.x + w, at.y }, { at.x, at.y + size }, color);
        }

        KeyEase easeOf(const ClipSource& c, const KeyRef& k)
        {
            const auto in = [&](const auto& keys) -> const auto* { for (const auto& x : keys) if (x.frame == k.frame) return &x; return static_cast<decltype(&keys[0])>(nullptr); };
            if (k.kind == RowKind::Bone) for (const auto& b : c.bones) if (b.name == k.row) { if (const auto* r = in(b.rotations)) return r->ease; if (const auto* p = in(b.positions)) return p->ease; if (const auto* s = in(b.scales)) return s->ease; }
            if (k.kind == RowKind::Handle) for (const auto& h : c.handles) if (h.name == k.row) { if (const auto* p = in(h.places)) return p->ease; if (const auto* b = in(h.bends)) return b->ease; if (in(h.hold)) return KeyEase::Hold; }
            if (k.kind == RowKind::Morph || k.kind == RowKind::Curve) for (const auto& r : k.kind == RowKind::Morph ? c.morphs : c.curves) if (r.name == k.row) if (const auto* x = in(r.keys)) return x->ease;
            return KeyEase::Smooth;
        }
        const ClipSource::Keys<f32>* numbersOf(const ClipSource& c, RowKind kind, const std::string& row)
        {
            if (kind != RowKind::Morph && kind != RowKind::Curve) return nullptr;
            for (const auto& r : kind == RowKind::Morph ? c.morphs : c.curves) if (r.name == row) return &r.keys;
            return nullptr;
        }
        std::string plainPath(const std::string& p) { return p.ends_with(".achanim") ? p : std::string(); }
    }

    // ---- which clip, on whom ---------------------------------------------------------------------------------------------
    const content::SkeletonAsset* EditorApp::clipSkeleton() const
    {
        const auto* s = m_scene.isValid(m_clip.entity) ? m_scene.registry().tryGet<SkinnedMeshComponent>(m_clip.entity) : nullptr;
        return s ? m_assets->skeleton(s->skeleton.id) : nullptr;
    }

    // The character's meshes with the same bones: body, eyes, clothes.
    std::vector<EntityId> EditorApp::clipSkins() const
    {
        std::vector<EntityId> out, todo;
        if (!clipSkeleton()) return out;
        const u64 skeleton = m_scene.registry().tryGet<SkinnedMeshComponent>(m_clip.entity)->skeleton.id;
        todo.push_back(world::characterOf(m_scene, m_clip.entity));
        for (usize i = 0; i < todo.size(); ++i)
        {
            if (const auto* s = m_scene.registry().tryGet<SkinnedMeshComponent>(todo[i]); s && s->skeleton.id == skeleton) out.push_back(todo[i]);
            for (const EntityId c : m_scene.childrenOf(todo[i])) todo.push_back(c);
        }
        return out;
    }

    bool EditorApp::clipEditing() const
    {
        return m_bottomTab == kClipTab && m_rightTab != kRigTab && !m_playing && m_clip.id != 0 && clipSkeleton() && m_clip.pose.boneCount() == clipSkeleton()->bones.size() && m_scene.isValid(m_selected) &&
               world::characterOf(m_scene, m_selected) == world::characterOf(m_scene, m_clip.entity);
    }

    void EditorApp::editClip(u64 id)
    {
        const content::SkeletonAsset* skel = clipSkeleton();
        const content::AnimClipAsset* clip = m_assets->animClip(id);
        if (!skel || !clip) { if (clip) notify("Select a character to edit its animation on"); return; }
        anim::OpenReport rep;
        const bool foreign = !clip->source;
        m_clip.source = anim::openClip(*skel, *clip, 0.002f, &rep);
        if (foreign) ACH_LOG_INFO("Studio", "{}: {} keys became {}, at most {:.1f} mm off", clip->name, rep.keysBefore, rep.keysAfter, rep.worstMeters * 1000.0f);
        m_clip.id = id;
        m_clip.frame = 0.0f;
        m_clip.playing = m_clip.open = m_clip.held = m_clip.loose = false;
        m_clip.fit = true;
        m_clip.scroll = 0.0f;
        m_clip.selected.clear();
        m_clip.undo.clear();
        m_clip.redo.clear();
        ++m_clip.version;
    }

    u64 EditorApp::addClipFile(std::string name, const char* folder, ClipSource source)
    {
        const content::SkeletonAsset* skel = clipSkeleton();
        if (!skel) return 0;
        for (char& c : name) if (static_cast<u8>(c) < 32 || std::string_view("\\/:*?\"<>|# .").find(c) != std::string_view::npos) c = '_';
        const std::string root = m_assets->contentRoot(), dir = root + folder;
        std::string path;
        for (i32 n = 1; n < 1000; ++n)  // neither on the disk nor made a moment ago
        {
            const std::string disk = anim::makeUniqueClipFilePath(dir, n == 1 ? name : std::format("{}_{}", name, n));
            path = disk.starts_with(root) ? disk.substr(root.size()) : disk;
            if (!m_assets->animClip(content::AssetDatabase::idFromPath(path))) break;
        }
        content::AnimClipAsset clip;
        clip.name = std::filesystem::path(path).stem().string();
        anim::bakeSource(*skel, std::move(source), clip);
        return m_assets->addAnimClip(path, std::move(clip));
    }

    void EditorApp::newClip(std::string name, ClipSource source)
    {
        const u64 id = addClipFile(std::move(name), "Content/Animations", std::move(source));
        if (!id) return;
        editClip(id);
        m_clip.unsaved.insert(id);
        m_selectedAsset = id;
    }

    // Before every change: a step to go back to. Clips that are not files of their own (built in, from a glTF) are copied first.
    bool EditorApp::changeClip()
    {
        const content::AnimClipAsset* clip = m_assets->animClip(m_clip.id);
        if (!clip || !clipSkeleton()) return false;
        if (plainPath(clip->path).empty())
        {
            const u64 was = m_clip.id;
            const f32 frame = m_clip.frame;
            const KeySet selected = m_clip.selected;
            newClip(clip->name, m_clip.source);
            m_clip.frame    = frame;
            m_clip.selected = selected;
            m_clip.fit      = false;
            if (m_scene.registry().get<SkinnedMeshComponent>(m_clip.entity).clip.id == was)
            {
                beginEdit("Own Animation");
                for (const EntityId e : clipSkins()) if (auto& c = m_scene.registry().get<SkinnedMeshComponent>(e).clip; c.id == was) c.id = m_clip.id;
            }
            notify(std::format("This animation belongs to the engine or to an imported file: you are editing a copy, {}", m_assets->nameOf(m_clip.id)));
        }
        if (!m_clip.open)
        {
            m_clip.undo.push_back(m_clip.source);
            if (m_clip.undo.size() > kMostUndo) m_clip.undo.erase(m_clip.undo.begin());
            m_clip.redo.clear();
            m_clip.open = true;
        }
        m_clip.unsaved.insert(m_clip.id);
        return true;
    }

    void EditorApp::clipChanged()
    {
        const content::SkeletonAsset* skel = clipSkeleton();
        content::AnimClipAsset* clip = m_assets->editAnimClip(m_clip.id);
        if (!skel || !clip) return;
        anim::bakeSource(*skel, m_clip.source, *clip);
        m_clip.source = *clip->source;
        m_clip.frame  = std::clamp(m_clip.frame, 0.0f, static_cast<f32>(m_clip.source.frames));
        const KeySet there = anim::allKeys(m_clip.source);
        std::erase_if(m_clip.selected, [&](const KeyRef& k) { return !there.contains(k); });
        ++m_clip.version;
    }

    void EditorApp::undoClip(bool forward)
    {
        auto& from = forward ? m_clip.redo : m_clip.undo;
        auto& to   = forward ? m_clip.undo : m_clip.redo;
        if (from.empty()) { notify(forward ? "Nothing to redo in this animation" : "Nothing to undo in this animation"); return; }
        to.push_back(m_clip.source);
        m_clip.source = std::move(from.back());
        from.pop_back();
        m_clip.open = m_clip.held = m_clip.loose = false;
        m_clip.unsaved.insert(m_clip.id);
        clipChanged();
        notify(forward ? "Redo in the animation" : "Undo in the animation");
    }

    bool EditorApp::writeClip(u64 id)
    {
        const content::AnimClipAsset* clip = m_assets->animClip(id);
        if (!clip) return true;
        content::AnimClipAsset file = *clip;
        const anim::ClipCompressionReport rep = anim::compressAnimClip(file, clipSkeleton());
        const std::string disk = std::filesystem::path(clip->path).is_absolute() ? clip->path : m_assets->contentRoot() + clip->path;
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(disk).parent_path(), ec);
        if (!anim::saveAnimClipFile(disk, file)) { notify(std::format("Cannot write {}", disk)); ACH_LOG_ERROR("Studio", "Cannot write {}", disk); return false; }
        ACH_LOG_INFO("Studio", "Saved {}: {} frames, {} keys set, {:.1f} KB played", clip->path, clip->source ? clip->source->frames : 0, clip->source ? anim::allKeys(*clip->source).size() : 0, static_cast<f32>(rep.compressedBytes) / 1024.0f);
        return true;
    }

    void EditorApp::saveClips()
    {
        if (m_clip.unsaved.empty()) return;
        for (auto it = m_clip.unsaved.begin(); it != m_clip.unsaved.end();)
        {
            if (!writeClip(*it)) return;
            it = m_clip.unsaved.erase(it);
        }
        notify("Saved the animation");
    }

    // ---- posing the character ----------------------------------------------------------------------------------------------
    void EditorApp::previewClip(f32 dt)
    {
        if (m_selected != m_clip.lastSelected)
        {
            m_clip.lastSelected = m_selected;
            if (const EntityId e = rigEntity(); m_scene.isValid(e) && e != m_clip.entity)
            {
                const content::SkeletonAsset* before = clipSkeleton();
                releaseClipPose();
                m_clip.entity = e;
                m_clip.limbs = {};
                m_clip.limbsOf = 0;
                m_clip.offered = ecs::kNullEntity;
                // Its own animation opens instead (drawClipPanel); one with a graph shows the open one, if that fits its bones.
                const auto* plays = m_scene.registry().tryGet<SkinnedMeshComponent>(e);
                if (before != clipSkeleton() || (plays && !plays->useAnimGraph && plays->clip.id && plays->clip.id != m_clip.id)) { m_clip.id = 0; m_clip.source = {}; }
            }
        }
        const bool busy = m_ui.anyItemActive() || m_gizmoDragAxis >= 0 || m_window->input().mouseDown[0];
        if (!busy) m_clip.open = m_clip.held = false;

        const content::SkeletonAsset* skel = clipSkeleton();
        if (m_bottomTab != kClipTab || m_playing || !skel || !m_clip.id) { releaseClipPose(); return; }
        const u64 skeletonId = m_scene.registry().get<SkinnedMeshComponent>(m_clip.entity).skeleton.id;
        if (m_clip.limbsOf != skeletonId) { m_clip.limbs = anim::limbsOf(*skel); m_clip.mirror = content::mirrorBones(*skel); m_clip.limbsOf = skeletonId; }
        if (m_clip.handles) m_clip.controls = anim::controlRig(*skel, m_clip.limbs, m_assets->rig(skeletonId)); else m_clip.controls.clear();  // T22.3

        const f32 end = static_cast<f32>(m_clip.source.frames);
        if (m_clip.playing)
        {
            m_clip.loose = false;
            m_clip.frame += dt * m_clip.source.rate * kSpeed[std::clamp(m_clip.speed, 0, 4)];
            if (m_clip.frame >= end)
            {
                if (m_clip.source.looping) m_clip.frame = std::fmod(m_clip.frame, end);
                else if (m_clip.frame > end + m_clip.source.rate * 0.4f) m_clip.frame = 0.0f;  // stands a moment before it starts again
            }
        }
        const f32 shown = (std::min)(m_clip.frame, end);
        if (!m_clip.loose && (m_clip.poseFrame != shown || m_clip.poseVersion != m_clip.version || m_clip.pose.boneCount() != skel->bones.size()))
        {
            anim::sampleSource(*skel, m_clip.source, shown, m_clip.pose);
            m_clip.poseFrame   = shown;
            m_clip.poseVersion = m_clip.version;
            m_clip.shown.reset();
        }
        if (!m_clip.shown) { m_clip.shown = std::make_shared<const anim::Pose>(m_clip.pose); m_clip.model = modelOf(*skel, m_clip.pose); }
        for (const EntityId e : clipSkins()) m_scene.registry().get<SkinnedMeshComponent>(e).givenPose = m_clip.shown;  // clothes go along
        m_clip.onScene = true;
    }

    void EditorApp::releaseClipPose()
    {
        if (!m_clip.onScene) return;
        m_scene.registry().each<SkinnedMeshComponent>([&](EntityId, SkinnedMeshComponent& s) { if (s.givenPose == m_clip.shown) s.givenPose.reset(); });
        m_clip.onScene = false;
        m_clip.loose = false;
        m_clip.shown.reset();
        m_clip.poseVersion = 0;
    }

    // `pose` is what the character should look like now. Bones that differ from the held pose get keys, or wait for "Key".
    void EditorApp::setClipPose(const anim::Pose& pose, const anim::Pose& before, i32 moved)
    {
        const content::SkeletonAsset* skel = clipSkeleton();
        std::vector<i32> changed;
        for (usize b = 0; b < skel->bones.size(); ++b)
        {
            const Quat d = before.rotations[b].conjugate() * pose.rotations[b];
            if (Vec3{ d.x, d.y, d.z }.lengthSq() > 1e-10f || (before.positions[b] - pose.positions[b]).lengthSq() > 1e-12f || (before.scales[b] - pose.scales[b]).lengthSq() > 1e-12f) changed.push_back(static_cast<i32>(b));
        }
        if (changed.empty()) return;
        if (!m_clip.autoKey) { m_clip.pose = pose; m_clip.loose = true; m_clip.shown.reset(); return; }
        if (!changeClip()) return;
        m_clip.source = m_clip.undo.back();  // a longer pull does not leave keys of a shorter one
        anim::keyHeldPose(m_clip.source, *skel, pose, changed, static_cast<i32>(std::lround(m_clip.frame)), moved);
        clipChanged();
    }

    bool EditorApp::clipHandle(Mat4& world)
    {
        if (!clipEditing() || m_selectedBone < 0 || static_cast<usize>(m_selectedBone) >= m_clip.model.size()) return false;
        world = m_clip.model[static_cast<usize>(m_selectedBone)] * m_scene.transform(m_clip.entity).world;
        return true;
    }

    void EditorApp::moveClipHandle(const Mat4& world)
    {
        const content::SkeletonAsset* skel = clipSkeleton();
        if (!skel || m_gizmoMode == GizmoMode::Scale) return;
        if (!m_clip.held)
        {
            m_clip.playing = false;
            if (const f32 whole = std::round(m_clip.frame); whole != m_clip.frame && !m_clip.loose) { m_clip.frame = whole; anim::sampleSource(*skel, m_clip.source, whole, m_clip.pose); }
            m_clip.start = m_clip.pose;
            m_clip.held  = true;
        }
        const Mat4 to = world * m_scene.transform(m_clip.entity).world.inverse();
        anim::Pose pose = m_clip.start;
        const anim::RigHandle* handle = clipControl(m_selectedBone);  // T22.3
        if (m_gizmoMode == GizmoMode::Rotate)
        {
            if (handle) (void)anim::turnHandle(*skel, m_clip.limbs, *handle, pose, world::rotationOf(to), m_clip.feetStay);
            else anim::turnBone(*skel, m_clip.limbs, pose, m_selectedBone, world::rotationOf(to), m_clip.feetStay);
        }
        else if (!(handle ? anim::moveHandle(*skel, m_clip.limbs, *handle, pose, to.getTranslation(), m_clip.feetStay) : anim::pullBone(*skel, m_clip.limbs, pose, m_selectedBone, to.getTranslation(), m_clip.feetStay)))
        {
            if (m_window->input().mousePressed[0] || m_clip.refused != m_selectedBone) notify("This bone hangs directly on the body: turn it instead (E)");
            m_clip.refused = m_selectedBone;
            return;
        }
        anim::keepHeld(*skel, m_clip.source, m_clip.frame, pose, m_selectedBone);
        setClipPose(pose, m_clip.start, m_selectedBone);
    }

    // ---- handles and poses (T22.3) --------------------------------------------------------------------------------------------
    const anim::RigHandle* EditorApp::clipControl(i32 bone) const
    {
        for (const auto& h : m_clip.controls) if (h.bone == bone) return &h;
        return nullptr;
    }

    // Holds the hand or foot that is selected from this frame on, or lets it go.
    void EditorApp::holdClipLimb()
    {
        const content::SkeletonAsset* skel = clipSkeleton();
        if (!skel || !m_clip.id || m_selectedBone < 0 || static_cast<usize>(m_selectedBone) >= skel->bones.size()) return;
        const std::string bone = skel->bones[static_cast<usize>(m_selectedBone)].name;
        const i32 frame = static_cast<i32>(std::lround((std::min)(m_clip.frame, static_cast<f32>(m_clip.source.frames))));
        const bool hold = anim::holdAt(m_clip.source, bone, static_cast<f32>(frame)) < 0.5f;
        const anim::Pose pose = m_clip.pose;
        ClipSource next = m_clip.source;
        if (!anim::switchHandle(next, *skel, m_clip.limbs, bone, frame, pose, hold)) { notify("Only hands and feet can be held"); return; }
        if (!changeClip()) return;
        m_clip.source = std::move(next);
        m_clip.playing = m_clip.loose = false;
        m_clip.frame = static_cast<f32>(frame);
        m_clip.rowKind = RowKind::Handle;
        m_clip.rowName = bone;
        clipChanged();
        notify(std::format("{} {} frame {}", bone, hold ? "is held from" : "is free again from", frame));
    }

    void EditorApp::drawClipHandles()
    {
        const content::SkeletonAsset* skel = clipSkeleton();
        const Mat4& W = m_scene.transform(m_clip.entity).world;
        const auto& m = m_clip.model;
        const auto at = [&](i32 b) { return m[static_cast<usize>(b)].getTranslation(); };
        if (m_clip.controls.empty() || m.size() < skel->bones.size()) return;
        const anim::Limbs& l = m_clip.limbs;
        const f32 unit = l.hips >= 0 && l.head >= 0 ? std::clamp((skel->bones[static_cast<usize>(l.head)].inverseBindMatrix.inverse().getTranslation() - skel->bones[static_cast<usize>(l.hips)].inverseBindMatrix.inverse().getTranslation()).length() * 0.16f, 0.01f, 2.0f) : 0.1f;
        for (const anim::RigHandle& h : m_clip.controls)
        {
            const bool chosen = h.bone == m_selectedBone;
            const std::string& name = skel->bones[static_cast<usize>(h.bone)].name;
            const bool held = h.kind == anim::HandleKind::Limb && anim::holdAt(m_clip.source, name, (std::min)(m_clip.frame, static_cast<f32>(m_clip.source.frames))) > 0.5f;
            const u32 color = chosen ? rgba(255, 170, 60) : h.limb < 0 ? rgba(255, 225, 100) : h.limb % 2 ? rgba(255, 110, 110) : rgba(110, 170, 255);
            const Quat turn = world::rotationOf(skel->bones[static_cast<usize>(h.bone)].inverseBindMatrix * m[static_cast<usize>(h.bone)] * W);  // since the rest pose
            const Vec3 c = W.transformPoint(at(h.bone)), x = turn.rotate({ 1, 0, 0 }), y = turn.rotate({ 0, 1, 0 }), z = turn.rotate({ 0, 0, 1 });
            const f32 size = unit * (h.kind == anim::HandleKind::Hips ? 1.9f : h.kind == anim::HandleKind::Chain ? 1.4f : h.kind == anim::HandleKind::Limb ? 0.8f : 0.3f);
            m_overlay.circle(c, x, z, size, color, true, 32);
            if (h.kind == anim::HandleKind::Hips) m_overlay.circle(c, x, z, size * 0.92f, color, true, 32);
            if (h.kind == anim::HandleKind::Bend || held) { m_overlay.circle(c, x, y, size, color, true, 24); m_overlay.circle(c, y, z, size, color, true, 24); }
        }
    }

    // Poses to use again: files with the first frame of an animation, in Content/Poses.
    void EditorApp::drawClipPoses(f32 whole)
    {
        ClipView& v = m_clip;
        const content::SkeletonAsset* skel = clipSkeleton();
        if (!skel || v.pose.boneCount() != skel->bones.size()) return;
        m_ui.heading("Poses");
        std::vector<std::string> names{ "(choose a pose)" };
        std::vector<u64> ids{ 0 };
        for (const u64 id : m_assets->animClips())
            if (const content::AnimClipAsset* c = m_assets->animClip(id); c && c->path.find("Content/Poses/") != std::string::npos) { ids.push_back(id); names.push_back(c->name); }
        const bool bone = m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < skel->bones.size();
        const i32 below = bone && v.poseBelow ? m_selectedBone : -1;
        v.savedPose = std::clamp(v.savedPose, 0, static_cast<i32>(ids.size()) - 1);
        m_ui.combo("Pose##clipPose", v.savedPose, names);
        m_ui.dragFloat("Strength##clipPose", v.poseStrength, 0.01f, 0.0f, 1.0f);
        m_ui.checkbox("Mirrored##clipPose", v.poseMirrored);
        m_ui.checkbox("Selected Part##clipPose", v.poseBelow);
        m_ui.tooltip("Using or saving a pose takes only the selected bone and what hangs on it: a fist, a face, an arm.");
        if (v.savedPose > 0 && m_ui.button("Use Pose##clipPose", { whole, 0 }))
            if (const content::AnimClipAsset* c = m_assets->animClip(ids[static_cast<usize>(v.savedPose)]))
            {
                const anim::Pose before = v.pose;
                v.playing = false;
                v.frame = std::round(v.frame);
                setClipPose(anim::blendSavedPose(*skel, before, anim::openClip(*skel, *c), v.poseMirrored ? std::span<const i32>(v.mirror) : std::span<const i32>(), v.poseStrength, below), before, -1);
                v.open = false;
            }
        m_ui.inputText("Pose Name##clipPose", v.poseName);
        if (!v.poseName.empty() && m_ui.button("Save Pose##clipPose", { whole, 0 }))
        {
            ClipSource s;
            s.frames  = 1;
            s.looping = false;
            std::vector<i32> bones;
            for (i32 b = 0; b < static_cast<i32>(skel->bones.size()); ++b)
            {
                i32 up = b;
                while (below >= 0 && up >= 0 && up != below) up = skel->bones[static_cast<usize>(up)].parentIndex;
                if (below < 0 || up == below) bones.push_back(b);
            }
            anim::keyPose(s, *skel, v.pose, bones, 0);
            if (const u64 id = addClipFile(v.poseName, "Content/Poses", std::move(s)); id && writeClip(id)) notify(std::format("Saved the pose {} ({} bones)", m_assets->nameOf(id), bones.size()));
        }
        m_ui.spacing();
    }

    void EditorApp::keyNow()
    {
        const content::SkeletonAsset* skel = clipSkeleton();
        if (!skel || !m_clip.id) return;
        const i32 frame = static_cast<i32>(std::lround((std::min)(m_clip.frame, static_cast<f32>(m_clip.source.frames))));
        const anim::Pose pose = m_clip.pose;
        std::vector<i32> bones;
        if (m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < skel->bones.size() && !m_clip.loose) bones.push_back(m_selectedBone);
        else for (usize b = 0; b < skel->bones.size(); ++b) bones.push_back(static_cast<i32>(b));
        if (!changeClip()) return;
        anim::keyHeldPose(m_clip.source, *skel, pose, bones, frame, bones.size() == 1 ? bones[0] : -1);
        m_clip.loose = m_clip.playing = false;
        m_clip.frame = static_cast<f32>(frame);
        clipChanged();
        notify(bones.size() == 1 ? std::format("Key for {} at frame {}", skel->bones[static_cast<usize>(bones[0])].name, frame) : std::format("Key for the whole pose at frame {}", frame));
    }

    // ---- in the viewport ------------------------------------------------------------------------------------------------------
    void EditorApp::drawClipOverlay()
    {
        if (!clipEditing()) return;
        const content::SkeletonAsset* skel = clipSkeleton();
        const Mat4& W = m_scene.transform(m_clip.entity).world;
        const EditorCamera& cam = m_viewports[m_activeViewport].camera;
        const auto bones = [&](const std::vector<Mat4>& m, u32 color, bool joints) {
            for (usize i = 0; i < skel->bones.size() && i < m.size(); ++i)
            {
                const Vec3 at = (m[i] * W).getTranslation();
                const bool chosen = joints && static_cast<i32>(i) == m_selectedBone;
                const u32 c = chosen ? rgba(255, 170, 60) : color;
                if (const i32 p = skel->bones[i].parentIndex; p >= 0) m_overlay.line((m[static_cast<usize>(p)] * W).getTranslation(), at, c, true);
                if (joints) m_overlay.circle(at, cam.right(), cam.up(), (at - cam.position.toFloat()).length() * (chosen ? 0.010f : 0.005f), c, true, 8);
                if (Vec2 s{}; joints && !m_options.uiScript.empty() && worldToScreen(m_activeViewport, at, s)) m_ui.mark("bone:" + skel->bones[i].name, { s.x - 1, s.y - 1, 2, 2 });
            }
        };
        const std::string bone = m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < skel->bones.size() ? skel->bones[static_cast<usize>(m_selectedBone)].name : std::string();
        const f32 now = (std::min)(m_clip.frame, static_cast<f32>(m_clip.source.frames));
        if (m_clip.ghosts && !m_clip.playing)
        {
            std::vector<i32> frames = bone.empty() ? std::vector<i32>{} : anim::keyFrames(m_clip.source, RowKind::Bone, bone);
            if (frames.size() < 2) { std::set<i32> all; for (const KeyRef& k : anim::allKeys(m_clip.source)) if (k.kind == RowKind::Bone) all.insert(k.frame); frames.assign(all.begin(), all.end()); }
            i32 before = -1, after = -1;
            for (const i32 f : frames) { if (static_cast<f32>(f) < now - 0.01f) before = f; if (after < 0 && static_cast<f32>(f) > now + 0.01f) after = f; }
            const auto ghost = [&](i32 f, u32 color) { if (f < 0) return; anim::Pose p; anim::sampleSource(*skel, m_clip.source, static_cast<f32>(f), p); bones(modelOf(*skel, p), color, false); };
            ghost(before, rgba(90, 150, 255, 150));
            ghost(after, rgba(110, 230, 120, 150));
        }
        bones(m_clip.model, rgba(150, 190, 255, m_clip.playing ? 70 : m_clip.handles ? 110 : 170), true);
        if (!m_clip.playing) drawClipHandles();
        if (m_clip.path && !bone.empty())
        {
            if (m_clip.wayVersion != m_clip.version || m_clip.wayBone != m_selectedBone)
            {
                m_clip.way.clear();
                anim::Pose p;
                std::vector<Mat4> m;
                for (i32 f = 0; f <= m_clip.source.frames; ++f) { anim::sampleSource(*skel, m_clip.source, static_cast<f32>(f), p); anim::computeModelMatrices(*skel, p, m); m_clip.way.push_back(m[static_cast<usize>(m_selectedBone)].getTranslation()); }
                m_clip.wayVersion = m_clip.version;
                m_clip.wayBone    = m_selectedBone;
            }
            const std::vector<i32> keys = anim::keyFrames(m_clip.source, RowKind::Bone, bone);
            for (usize f = 0; f < m_clip.way.size(); ++f)
            {
                const Vec3 at = W.transformPoint(m_clip.way[f]);
                if (f) m_overlay.line(W.transformPoint(m_clip.way[f - 1]), at, rgba(255, 210, 90, 190), true);
                const bool key = std::binary_search(keys.begin(), keys.end(), static_cast<i32>(f));
                m_overlay.circle(at, cam.right(), cam.up(), (at - cam.position.toFloat()).length() * (key ? 0.0045f : 0.0015f), key ? rgba(255, 245, 200) : rgba(255, 210, 90, 160), true, 6);
            }
        }
        if (const Vec3 go = m_clip.source.travel; m_clip.ground && go.lengthSq() > 1e-6f)  // the ground goes by, as it will in the game
        {
            const Vec3 way = go.normalized(), side = Vec3::cross({ 0, 1, 0 }, way).normalized();
            const f32 gone = std::fmod(go.length() * now / static_cast<f32>(m_clip.source.frames), 0.25f);
            for (i32 i = -8; i <= 8; ++i)
            {
                const Vec3 c = way * (static_cast<f32>(i) * 0.25f - gone);
                m_overlay.line(W.transformPoint(c - side * 0.6f), W.transformPoint(c + side * 0.6f), rgba(200, 200, 210, 110), false);
            }
        }
    }

    // ---- the panel ---------------------------------------------------------------------------------------------------------------
    void EditorApp::drawClipPanel(const Rect& r)
    {
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale;
        const platform::InputState& in = m_ui.input();
        const content::SkeletonAsset* skel = clipSkeleton();
        if (!skel)
        {
            m_ui.textWrapped("Select a character: something with a skinned mesh. Its animations are made and changed here.", st.textDim);
            return;
        }
        ClipView& v = m_clip;
        if (!v.id && v.offered != v.entity)  // what this character plays already
        {
            v.offered = v.entity;
            if (const auto& plays = m_scene.registry().get<SkinnedMeshComponent>(v.entity); !plays.useAnimGraph && plays.clip.id) editClip(plays.clip.id);
        }
        const content::AnimClipAsset* clip = m_assets->animClip(v.id);
        if (!clip && v.id) { v.id = 0; v.source = {}; }

        // ---- which one ----
        std::vector<std::string> names{ clip ? "(another one)" : "(choose an animation)" };
        std::vector<u64> ids{ 0 };
        i32 chosen = 0;
        for (const u64 id : m_assets->animClips())
        {
            const content::AnimClipAsset* c = m_assets->animClip(id);
            if (!c || c->path.starts_with("selftest://") || c->path.starts_with("preview://") || c->path.find("Content/Poses/") != std::string::npos) continue;
            const usize tracks = c->compressed.valid ? c->compressed.tracks.size() : c->tracks.size();
            usize fits = 0;
            if (c->compressed.valid) for (const auto& t : c->compressed.tracks) fits += skel->findBone(t.boneName) >= 0;
            else for (const auto& t : c->tracks) fits += skel->findBone(t.boneName) >= 0;
            if (id != v.id && tracks && fits * 2 < tracks) continue;
            if (id == v.id) chosen = static_cast<i32>(ids.size());
            ids.push_back(id);
            names.push_back(c->name + (v.unsaved.contains(id) ? " *" : ""));
        }
        const bool wide = r.w > 1250.0f * s;  // two columns of settings
        const f32 sideW = (wide ? 540.0f : 270.0f) * s;
        const Rect all = m_ui.contentRegion();
        const Rect side{ r.right() - sideW, all.y - st.itemSpacing, sideW, r.bottom() - all.y + st.itemSpacing };
        const f32 rowH = m_ui.frameHeight();
        m_ui.beginPanel("##clipPick", { all.x - st.padding, all.y - st.padding, 250.0f * s + st.padding * 2, rowH + st.padding * 2 }, false, 0);
        if (m_ui.combo("##clipPick", chosen, names) && chosen > 0 && ids[static_cast<usize>(chosen)] != v.id) { editClip(ids[static_cast<usize>(chosen)]); }
        m_ui.endPanel();

        // ---- buttons ----
        const Rect bar{ all.x + 262.0f * s, all.y, side.x - all.x - 262.0f * s - 6.0f * s, rowH };
        const f32 barH = static_cast<f32>(v.barRows) * (rowH + st.itemSpacing) - st.itemSpacing;
        m_ui.beginPanel("##clipBar", { bar.x - st.padding, bar.y - st.padding, bar.w + st.padding * 2, barH + st.padding * 2 }, false, 0);
        f32 used = 0.0f;
        i32 barRows = 1;
        const auto button = [&](const char* label, const char* tip, bool on = false) {
            const f32 w = m_ui.textWidth(std::string_view(label).substr(0, std::string_view(label).find("##"))) + st.framePadding * 4;
            if (used > 0.0f && used + w > bar.w) { used = 0.0f; ++barRows; } else if (used > 0.0f) m_ui.sameLine(3.0f * s);  // on to the next row
            used += w + 3.0f * s;
            const bool hit = m_ui.button(label);
            if (on) m_ui.draw().rect(m_ui.lastItem().rect, st.accent);
            m_ui.tooltip(tip);
            return hit; };
        if (button("New##clip", "A new animation for this character. It starts with one key for the pose on the screen."))
        {
            v.newName = m_scene.name(world::characterOf(m_scene, v.entity)) + " Animation";
            m_ui.openPopup("##clipNew");
            v.focusName = true;
        }
        if (m_ui.beginPopup("##clipNew", 320.0f * s))
        {
            if (v.focusName) { m_ui.focusText("Name##clipNew", v.newName, true); v.focusName = false; }
            const std::string* typing = m_ui.typing("Name##clipNew");
            const std::string typed = typing ? *typing : v.newName;
            const bool enter = typing && in.pressed(VK_RETURN);
            m_ui.inputText("Name##clipNew", v.newName);
            if ((m_ui.button("Create##clipNew", { m_ui.availableWidth(), 0 }) || enter) && !typed.empty()) { v.makeNew = true; v.newName = typed; m_ui.closeCurrentPopup(); }
            if (in.pressed(VK_ESCAPE)) m_ui.closeCurrentPopup();
            m_ui.endPopup();
        }
        if (v.makeNew)
        {
            v.makeNew = false;
            ClipSource c;
            std::vector<i32> bones;
            for (usize b = 0; b < skel->bones.size(); ++b) bones.push_back(static_cast<i32>(b));
            anim::Pose p;
            p.setRestPose(*skel);
            if (v.id && v.pose.boneCount() == skel->bones.size()) p = v.pose;
            else if (const auto& m = m_scene.registry().get<SkinnedMeshComponent>(v.entity).boneModelMatrices; m.size() == skel->bones.size())  // as it stands there
                for (usize b = 0; b < m.size(); ++b)
                {
                    const i32 up = skel->bones[b].parentIndex;
                    const Mat4 own = up >= 0 ? m[b] * m[static_cast<usize>(up)].inverse() : m[b];
                    p.rotations[b] = world::rotationOf(own);
                    if (up < 0) p.positions[b] = own.getTranslation();
                }
            c.looping = true;
            anim::keyPose(c, *skel, p, bones, 0);
            newClip(v.newName, std::move(c));
        }
        bool wantKey = false, wantCopy = false, wantPaste = false, wantErase = false, wantFlip = false, toKeyBefore = false, toKeyAfter = false, wantPlay = false;
        if (v.id)
        {
            toKeyBefore = button("|<##clip", "To the key before ( , )");
            wantPlay    = button(v.playing ? "Pause##clip" : "Play##clip", "Space", v.playing);
            toKeyAfter  = button(">|##clip", "To the next key ( . )");
            wantKey     = button("Key##clip", "A key for the selected bone at this frame, or for the whole pose when no bone is selected or a pose is waiting (K)", v.loose);
            if (button("Auto Key##clip", "What you move in the viewport gets a key at once. Off: it waits for Key, and is forgotten when the frame changes.", v.autoKey)) v.autoKey = !v.autoKey;
            if (button("Feet Stay##clip", "Moving or turning the hips leaves the feet where they are.", v.feetStay)) v.feetStay = !v.feetStay;
            if (button("Handles##clip", "Big rings to pose with: hips, chest and head bend the body, hands and feet take their limb along, elbows and knees swing. Off: single bones.", v.handles)) v.handles = !v.handles;
            if (button("Rest Pose##clip", "The selected bone, or the whole body when none is selected (click \"All keys\"), goes back to its rest pose at this frame."))
            {
                anim::Pose p = v.pose;
                for (usize b = 0; b < skel->bones.size(); ++b)
                    if (m_selectedBone < 0 || m_selectedBone == static_cast<i32>(b)) { p.positions[b] = skel->bones[b].restPosition; p.rotations[b] = skel->bones[b].restRotation; p.scales[b] = skel->bones[b].restScale; }
                v.playing = false;
                v.frame = std::round(v.frame);
                v.start = v.pose;
                if (m_selectedBone >= 0) anim::keepHeld(*skel, v.source, v.frame, p, m_selectedBone);
                setClipPose(p, v.start, m_selectedBone);
            }
            wantFlip    = button("Mirror Pose##clip", "Left and right change places at this frame, for all bones.");
            if (button("Curves##clip", "Shows the numbers of the chosen row over time. Those of morphs and properties can be pulled up and down.", v.curves)) v.curves = !v.curves;
            if (button("Ghosts##clip", "The poses of the keys before (blue) and after (green) this frame.", v.ghosts)) v.ghosts = !v.ghosts;
            if (button("Path##clip", "The way of the selected bone through the whole clip.", v.path)) v.path = !v.path;
            if (button("Save##clip", "Writes the animation (also done when the scene is saved).", v.unsaved.contains(v.id))) saveClips();
        }
        m_ui.endPanel();
        v.barRows = barRows;
        if (!v.id)
        {
            m_ui.setCursor({ all.x, all.y + rowH + st.itemSpacing * 2 });
            m_ui.textWrapped("Choose an animation of this character above, or make a new one. Then click a bone in the viewport, pull it (W) or turn it (E), go to another frame and do it again.", st.textDim);
            return;
        }

        const f32 end = static_cast<f32>(v.source.frames);
        const auto goTo = [&](f32 f) { v.frame = std::clamp(f, 0.0f, end); v.playing = false; v.loose = false; };
        std::set<i32> stops;
        for (const KeyRef& k : anim::allKeys(v.source)) stops.insert(k.frame);

        // ---- rows ----
        struct Row { RowKind kind; std::string name, label; bool all; };
        std::vector<Row> rows{ { RowKind::Bone, "", "All keys", true } };
        std::vector<bool> has(skel->bones.size(), v.everyBone);
        for (const auto& b : v.source.bones) if (const i32 i = skel->findBone(b.name); i >= 0) has[static_cast<usize>(i)] = true;
        const std::string bone = m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < skel->bones.size() ? skel->bones[static_cast<usize>(m_selectedBone)].name : std::string();
        if (!bone.empty()) has[static_cast<usize>(m_selectedBone)] = true;
        for (const auto& c : v.source.curves) rows.push_back({ RowKind::Curve, c.name, c.name, false });
        for (const auto& c : v.source.morphs) rows.push_back({ RowKind::Morph, c.name, c.name, false });
        std::set<std::string> events;
        for (const auto& e : v.source.events) if (events.insert(e.name).second) rows.push_back({ RowKind::Event, e.name, "! " + e.name, false });
        for (const auto& h : v.source.handles) rows.push_back({ RowKind::Handle, h.name, h.name + " held", false });
        for (usize b = 0; b < has.size(); ++b) if (has[b]) rows.push_back({ RowKind::Bone, skel->bones[b].name, skel->bones[b].name, false });
        if (!v.rowName.empty() && std::none_of(rows.begin(), rows.end(), [&](const Row& x) { return x.kind == v.rowKind && x.name == v.rowName; })) v.rowName.clear();
        if (v.lastBone != m_selectedBone) { v.lastBone = m_selectedBone; if (!bone.empty())
            {
                v.rowKind = RowKind::Bone;
                v.rowName = bone;
                v.showRow = true;
                for (const auto& h : v.source.handles)  // the keys of a held limb are those of its handle
                    if ((bone == h.name || bone == h.middle || bone == h.upper) && anim::holdAt(v.source, h.name, v.frame) > 0.5f) { v.rowKind = RowKind::Handle; v.rowName = h.name; }
            } }


        // ---- where things are ----
        const f32 nameW = 170.0f * s, rulerH = rowH, lineH = 19.0f * s;
        const Rect area{ all.x, all.y + barH + st.itemSpacing, side.x - all.x - 6.0f * s, r.bottom() - all.y - barH - st.itemSpacing - st.padding };
        const Rect ruler{ area.x + nameW, area.y, area.w - nameW, rulerH };
        const Rect pinned{ area.x, ruler.bottom(), area.w, lineH };  // "All keys"
        const Rect tracks{ ruler.x, pinned.bottom(), ruler.w, area.h - rulerH - lineH };
        const Rect left{ area.x, tracks.y, nameW, tracks.h };
        const f32 margin = 14.0f * s;
        if (v.fitted != v.source.frames) { v.fitted = v.source.frames; v.fit = true; }
        if (v.fit) { v.pixels = (ruler.w - 2.0f * margin) / (std::max)(end, 1.0f); v.first = 0.0f; v.fit = false; }
        v.pixels = std::clamp(v.pixels, 0.5f, 80.0f * s);
        const auto rowY = [&](usize i) { return i == 0 ? pinned.y : tracks.y + static_cast<f32>(i - 1) * lineH - v.scroll; };
        const auto xOf = [&](f32 f) { return ruler.x + margin + (f - v.first) * v.pixels; };
        const auto frameAt = [&](f32 x) { return v.first + (x - ruler.x - margin) / v.pixels; };
        const Vec2 mouse{ in.mouseX, in.mouseY };
        const bool overPinned = m_ui.isHovering(pinned) && mouse.x >= tracks.x, overTracks = m_ui.isHovering(tracks) || overPinned, overRuler = m_ui.isHovering(ruler), over = m_ui.isHovering(area);
        if (over && in.wheel != 0.0f)
        {
            if (in.ctrl || overRuler) { const f32 at = frameAt(mouse.x); v.pixels = std::clamp(v.pixels * std::pow(1.2f, in.wheel), 0.5f, 80.0f * s); v.first = at - (mouse.x - ruler.x - margin) / v.pixels; }
            else v.scroll -= in.wheel * lineH * 3.0f;
        }
        if (over && in.mousePressed[2]) v.panning = true;
        if (!in.mouseDown[2]) v.panning = false;
        if (v.panning) v.first -= (mouse.x - v.lastMouse.x) / v.pixels;
        v.lastMouse = mouse;
        v.first = std::clamp(v.first, -10.0f, end);
        if (v.showRow)
        {
            for (usize i = 0; i < rows.size(); ++i)
                if (!rows[i].all && rows[i].kind == v.rowKind && rows[i].name == v.rowName)
                {
                    const f32 y = static_cast<f32>(i - 1) * lineH;
                    if (y < v.scroll) v.scroll = y;
                    if (y + lineH > v.scroll + tracks.h) v.scroll = y + lineH - tracks.h;
                }
            v.showRow = false;
        }
        v.scroll = std::clamp(v.scroll, 0.0f, (std::max)(0.0f, static_cast<f32>(rows.size() - 1) * lineH - tracks.h));

        // ---- mouse ----
        std::vector<std::pair<KeyRef, Vec2>> drawn;  // keys on the screen; those of "All keys" come as one with an empty row
        for (usize i = 0; i < rows.size(); ++i)
        {
            const f32 y = rowY(i) + lineH * 0.5f;
            if (i > 0 && (v.curves || y < tracks.y || y > tracks.bottom() + lineH)) continue;
            if (rows[i].all) for (const i32 f : stops) drawn.push_back({ { RowKind::Bone, "", f }, { xOf(static_cast<f32>(f)), y } });
            else for (const i32 f : anim::keyFrames(v.source, rows[i].kind, rows[i].name)) drawn.push_back({ { rows[i].kind, rows[i].name, f }, { xOf(static_cast<f32>(f)), y } });
        }
        // The curves of the chosen row.
        struct Line { std::string name; u32 color; std::vector<f32> values; };
        std::vector<Line> lines;
        f32 low = 0.0f, high = 1.0f;
        const ClipSource::Keys<f32>* numbers = numbersOf(v.source, v.rowKind, v.rowName);
        if (v.curves)
        {
            const u32 xyz[] = { rgba(240, 95, 85), rgba(120, 215, 95), rgba(95, 150, 255) };
            const i32 count = v.source.frames * 4 + 1;
            if (numbers) { Line l{ v.rowName, rgba(255, 210, 90), {} }; for (i32 k = 0; k < count; ++k) l.values.push_back(anim::valueAt(*numbers, static_cast<f32>(k) * 0.25f, v.source)); lines.push_back(std::move(l)); }
            else if (v.rowKind == RowKind::Bone && !v.rowName.empty())
                for (const auto& b : v.source.bones)
                {
                    const i32 i = skel->findBone(b.name);
                    if (b.name != v.rowName || i < 0) continue;
                    const content::BoneInfo& rest = skel->bones[static_cast<usize>(i)];
                    const bool places = v.showPlaces && !b.positions.empty();
                    for (i32 a = 0; a < 3; ++a) lines.push_back({ std::format("{} {}", places ? "Position (cm)" : "Rotation (deg)", "XYZ"[a]), xyz[a], {} });
                    for (i32 k = 0; k < count; ++k)
                    {
                        const f32 f = static_cast<f32>(k) * 0.25f;
                        const Vec3 x = places ? (anim::valueAt(b.positions, f, v.source, rest.restPosition) - rest.restPosition) * 100.0f : (rest.restRotation.conjugate() * anim::valueAt(b.rotations, f, v.source, rest.restRotation)).toEulerDegrees();
                        for (i32 a = 0; a < 3; ++a)
                        {
                            auto& to = lines[static_cast<usize>(a)].values;
                            to.push_back(places || to.empty() ? x[a] : x[a] + 360.0f * std::round((to.back() - x[a]) / 360.0f));  // 181 degrees, not -179
                        }
                    }
                }
            if (!lines.empty())
            {
                low = 1e30f; high = -1e30f;
                for (const Line& l : lines) for (const f32 x : l.values) { low = (std::min)(low, x); high = (std::max)(high, x); }
                const f32 more = (std::max)((high - low) * 0.12f, numbers ? 0.05f : 1.0f);
                low -= more; high += more;
                if (v.drag == ClipView::Drag::Value) { low = v.low; high = v.high; }  // the view keeps still while a value is pulled
            }
        }
        const auto yOf = [&](f32 x) { return tracks.bottom() - (x - low) / (high - low) * tracks.h; };
        if (v.curves && numbers) for (const auto& k : *numbers) drawn.push_back({ { v.rowKind, v.rowName, k.frame }, { xOf(static_cast<f32>(k.frame)), yOf(k.value) } });

        const auto family = [&](const KeyRef& k) { KeySet out; if (!k.row.empty()) return KeySet{ k }; for (const KeyRef& x : anim::allKeys(v.source)) if (x.frame == k.frame) out.insert(x); return out; };
        const std::pair<KeyRef, Vec2>* hot = nullptr;
        if (overTracks) for (const auto& d : drawn) if (std::abs(d.second.x - mouse.x) < 7.0f * s && std::abs(d.second.y - mouse.y) < 8.0f * s && (!hot || std::abs(d.second.x - mouse.x) < std::abs(hot->second.x - mouse.x))) hot = &d;
        using Drag = ClipView::Drag;
        if (over && in.mousePressed[0]) { m_ui.setKeyboardFocus(0); v.hasKeys = true; }
        if (overRuler && in.mousePressed[0]) v.drag = Drag::Frame;
        else if (overTracks && in.mousePressed[0])
        {
            v.dragStart = mouse;
            v.dragged = 0;
            if (hot)
            {
                const KeySet group = family(hot->first);
                const bool in_ = std::all_of(group.begin(), group.end(), [&](const KeyRef& k) { return v.selected.contains(k); });
                if (in.ctrl) { for (const KeyRef& k : group) if (in_) v.selected.erase(k); else v.selected.insert(k); }
                else if (!in_) { if (!in.shift) v.selected.clear(); v.selected.insert(group.begin(), group.end()); }
                if (!hot->first.row.empty()) { v.rowKind = hot->first.kind; v.rowName = hot->first.row; }
                v.drag = v.curves && numbers ? Drag::Value : Drag::Keys;
                v.copying = in.alt;
                v.grabbed = hot->first;
                v.low = low; v.high = high;
            }
            else
            {
                const i32 i = overPinned ? 0 : 1 + static_cast<i32>((mouse.y - tracks.y + v.scroll) / lineH);
                if (in.mouseDoubleClicked[0] && !v.curves && i > 0 && static_cast<usize>(i) < rows.size())  // a key here
                {
                    const Row row = rows[static_cast<usize>(i)];
                    const i32 f = std::clamp(static_cast<i32>(std::lround(frameAt(mouse.x))), 0, v.source.frames);
                    if (changeClip())
                    {
                        if (row.kind == RowKind::Bone) { anim::Pose p; anim::sampleSource(*skel, v.source, static_cast<f32>(f), p); const i32 b = skel->findBone(row.name); anim::keyPose(v.source, *skel, p, std::span(&b, 1), f); }
                        else if (row.kind == RowKind::Event) anim::keyNumber(v.source, row.kind, row.name, f, 1.0f);
                        else anim::keyNumber(v.source, row.kind, row.name, f, anim::valueAt(*numbersOf(v.source, row.kind, row.name), static_cast<f32>(f), v.source));
                        v.selected = { { row.kind, row.name, f } };
                        clipChanged();
                    }
                }
                else { v.drag = Drag::Box; if (!in.shift && !in.ctrl) v.selected.clear(); }
            }
        }
        if (v.drag == Drag::Frame) goTo(std::round(frameAt(mouse.x)));
        if (v.drag == Drag::Keys)
            if (const i32 by = static_cast<i32>(std::lround((mouse.x - v.dragStart.x) / v.pixels)); by != v.dragged && std::abs(mouse.x - v.dragStart.x) > 3.0f * s)
            {
                if (v.dragged == 0 && !v.open) { v.dragKeys = v.selected; }
                if (changeClip())
                {
                    v.source   = v.undo.back();
                    v.selected = anim::moveKeys(v.source, v.dragKeys, by, v.copying);
                    v.dragged  = by;
                    clipChanged();
                }
            }
        if (v.drag == Drag::Value && std::abs(mouse.y - v.dragStart.y) > 3.0f * s && changeClip())
        {
            const f32 x = low + (tracks.bottom() - std::clamp(mouse.y, tracks.y, tracks.bottom())) / tracks.h * (high - low);
            anim::keyNumber(v.source, v.grabbed.kind, v.grabbed.row, v.grabbed.frame, x);
            clipChanged();
        }
        const Rect box{ (std::min)(mouse.x, v.dragStart.x), (std::min)(mouse.y, v.dragStart.y), std::abs(mouse.x - v.dragStart.x), std::abs(mouse.y - v.dragStart.y) };
        if (!in.mouseDown[0])
        {
            if (v.drag == Drag::Box && box.w + box.h > 6.0f * s) for (const auto& d : drawn) if (box.contains(d.second.x, d.second.y)) { const KeySet g = family(d.first); v.selected.insert(g.begin(), g.end()); }
            v.drag = Drag::None;
        }

        // ---- keyboard ----
        if (!m_ui.wantsKeyboard() && !m_flying && !m_playing)
        {
            if (in.pressed(VK_SPACE)) wantPlay = true;
            if (!in.ctrl && in.pressed('K')) wantKey = true;
            if (!in.ctrl && in.pressed('H')) holdClipLimb();
            if (in.pressed(VK_OEM_COMMA)) toKeyBefore = true;
            if (in.pressed(VK_OEM_PERIOD)) toKeyAfter = true;
            if (in.pressed(VK_LEFT)) goTo(std::ceil(v.frame) - 1.0f);
            if (in.pressed(VK_RIGHT)) goTo(std::floor(v.frame) + 1.0f);
            if (in.pressed(VK_HOME)) goTo(0.0f);
            if (in.pressed(VK_END)) goTo(end);
            if (in.pressed(VK_DELETE)) wantErase = true;
            if (in.ctrl && in.pressed('C')) wantCopy = true;
            if (in.ctrl && in.pressed('V')) wantPaste = true;
            if (in.ctrl && in.pressed('X')) { wantCopy = true; wantErase = true; }
            if (in.ctrl && in.pressed('A')) v.selected = anim::allKeys(v.source);
        }
        if (wantPlay) { v.playing = !v.playing; v.loose = false; if (v.playing && v.frame >= end) v.frame = 0.0f; }
        if (toKeyBefore) { const auto it = stops.lower_bound(static_cast<i32>(std::ceil(v.frame))); goTo(it == stops.begin() ? 0.0f : static_cast<f32>(*std::prev(it))); }
        if (toKeyAfter) { const auto it = stops.upper_bound(static_cast<i32>(std::floor(v.frame))); goTo(it == stops.end() ? end : static_cast<f32>(*it)); }
        if (wantKey) keyNow();
        if (wantCopy && !v.selected.empty()) { v.copied = anim::takeKeys(v.source, v.selected); v.hasCopied = true; notify(std::format("{} keys copied", v.selected.size())); }
        if (wantErase && !v.selected.empty() && changeClip()) { anim::removeKeys(v.source, v.selected); v.selected.clear(); clipChanged(); }
        if (wantPaste && v.hasCopied && changeClip()) { v.selected = anim::putKeys(v.source, v.copied, static_cast<i32>(std::lround(v.frame))); clipChanged(); }
        if (wantFlip)
        {
            const anim::Pose flipped = anim::mirrorPose(*skel, v.mirror, v.pose);
            v.playing = false;
            v.frame = std::round(v.frame);
            v.start = v.pose;
            setClipPose(flipped, v.start, -1);
        }

        // ---- drawing ----
        ui::DrawList& dl = m_ui.draw();
        dl.pushClip(area);
        dl.rectFilled(area, rgba(22, 23, 27));
        dl.rectFilled(ruler, rgba(34, 36, 42));
        dl.pushClip(tracks);
        dl.rectFilled({ xOf(0.0f), tracks.y, xOf(end) - xOf(0.0f), tracks.h }, rgba(29, 31, 36));
        const i32 step = rulerStep(v.pixels, 46.0f * s), small_ = rulerStep(v.pixels, 9.0f * s);
        for (i32 f = 0; f <= v.source.frames; f += small_) { const f32 x = std::floor(xOf(static_cast<f32>(f))); dl.line({ x, tracks.y }, { x, tracks.bottom() }, f % step == 0 ? rgba(52, 55, 64) : rgba(38, 40, 47)); }
        dl.popClip();
        for (usize i = 0; i < rows.size(); ++i)
        {
            const Rect row{ left.x, rowY(i), nameW, lineH }, shown = i == 0 ? row : left;
            if (i > 0 && (row.bottom() < tracks.y || row.y > tracks.bottom())) continue;
            dl.pushClip(shown);
            const bool on = !rows[i].all && rows[i].kind == v.rowKind && rows[i].name == v.rowName, hover = m_ui.isHovering(row) && shown.contains(mouse.x, mouse.y);
            if (on || hover) dl.rectFilled(row, on ? rgba(56, 72, 104) : rgba(40, 43, 51));
            const u32 color = rows[i].all ? st.textDim : rows[i].kind == RowKind::Event ? rgba(245, 190, 100) : rows[i].kind == RowKind::Bone ? st.text : rgba(150, 215, 235);
            m_ui.drawText(dl, { row.x + 6.0f * s, row.y + (lineH - st.fontSize * s) * 0.4f }, rows[i].label, color, left.right() - 4.0f * s);
            m_ui.mark("row:" + (rows[i].all ? std::string("all") : rows[i].name), row);
            if (hover && in.mousePressed[0])
            {
                v.rowKind = rows[i].kind;
                v.rowName = rows[i].name;
                v.selected.clear();
                if (rows[i].all) v.selected = anim::allKeys(v.source);
                else for (const i32 f : anim::keyFrames(v.source, rows[i].kind, rows[i].name)) v.selected.insert({ rows[i].kind, rows[i].name, f });
                if ((rows[i].kind == RowKind::Bone || rows[i].kind == RowKind::Handle) && !rows[i].all) m_selectedBone = v.lastBone = skel->findBone(rows[i].name);
                if (rows[i].all) m_selectedBone = v.lastBone = -1;
            }
            dl.popClip();
        }
        dl.pushClip(tracks);
        if (!v.curves)  // while a limb is held
            for (usize i = 1; i < rows.size(); ++i)
                if (const f32 y = rowY(i); rows[i].kind == RowKind::Handle && y < tracks.bottom() && y + lineH > tracks.y)
                    for (i32 f = 0; f < v.source.frames; ++f)
                        if (anim::holdAt(v.source, rows[i].name, static_cast<f32>(f)) > 0.5f) dl.rectFilled({ xOf(static_cast<f32>(f)), y + lineH * 0.35f, v.pixels + 0.5f, lineH * 0.3f }, rgba(110, 170, 255, 110));
        if (!v.curves)
            for (usize i = 0; i < rows.size(); ++i)
                if (const f32 y = rowY(i) + lineH; i > 0 && y > tracks.y && y < tracks.bottom()) dl.line({ tracks.x, y }, { tracks.right(), y }, rgba(36, 38, 44));
        for (usize l = 0; l < lines.size(); ++l)
        {
            const Line& c = lines[l];
            for (usize k = 1; k < c.values.size(); ++k) dl.line({ xOf(static_cast<f32>(k - 1) * 0.25f), yOf(c.values[k - 1]) }, { xOf(static_cast<f32>(k) * 0.25f), yOf(c.values[k]) }, c.color, 1.6f * s);
            m_ui.drawText(dl, { tracks.x + 8.0f * s, tracks.y + 4.0f * s + static_cast<f32>(l) * st.fontSize * s * 1.2f }, c.name, c.color);
        }
        if (!lines.empty()) for (const f32 x : { low, (low + high) * 0.5f, high }) { const std::string t = std::format("{:.2f}", x); m_ui.drawText(dl, { tracks.right() - m_ui.textWidth(t) - 6.0f * s, std::clamp(yOf(x) - 7.0f * s, tracks.y, tracks.bottom() - 16.0f * s) }, t, st.textDim); }
        if (v.curves && lines.empty()) m_ui.drawText(dl, { tracks.x + 12.0f * s, tracks.y + 10.0f * s }, "Choose a row on the left.", st.textDim);
        for (const auto& [k, at] : drawn)
        {
            bool on = v.selected.contains(k);
            if (k.row.empty()) { const KeySet g = family(k); on = std::all_of(g.begin(), g.end(), [&](const KeyRef& x) { return v.selected.contains(x); }); }
            const bool lit = hot && hot->first == k;
            if (k.row.empty()) dl.pushClip({ tracks.x, pinned.y, tracks.w, pinned.h }, false);
            const u32 color = on ? rgba(255, 170, 60) : lit ? rgba(250, 250, 255) : k.row.empty() ? rgba(130, 136, 150) : k.kind == RowKind::Event ? rgba(245, 190, 100) : rgba(190, 200, 220);
            if (k.kind == RowKind::Event) dl.triangle({ at.x - 5.0f * s, at.y - 6.0f * s }, { at.x + 5.0f * s, at.y - 6.0f * s }, { at.x, at.y + 6.0f * s }, color);
            else keyShape(dl, at, (lit ? 6.5f : 5.5f) * s, k.row.empty() ? KeyEase::Smooth : easeOf(v.source, k), color);
            m_ui.mark(std::format("key:{}:{}", k.row.empty() ? "all" : k.row, k.frame), { at.x - 1, at.y - 1, 2, 2 });
            if (k.row.empty()) dl.popClip();
        }
        if (v.drag == Drag::Box) { dl.rectFilled(box, ui::withAlpha(st.accent, 40)); dl.rect(box, st.accent); }
        dl.popClip();
        dl.pushClip({ ruler.x, area.y, ruler.w, area.h });
        for (i32 f = 0; f <= v.source.frames; f += step)
        {
            const f32 x = xOf(static_cast<f32>(f));
            dl.line({ x, ruler.bottom() - 5.0f * s }, { x, ruler.bottom() }, st.textDim);
            m_ui.drawText(dl, { x + 3.0f * s, ruler.y + 3.0f * s }, std::format("{}", f), st.textDim);
        }
        for (i32 f = 0; f <= v.source.frames; ++f) m_ui.mark(std::format("frame:{}", f), { xOf(static_cast<f32>(f)) - 1, ruler.y + ruler.h * 0.5f, 2, 2 });
        const f32 nowX = xOf((std::min)(v.frame, end));
        dl.line({ nowX, ruler.y }, { nowX, area.bottom() }, v.loose ? rgba(255, 110, 90) : st.accent, 2.0f);
        const std::string at = v.playing ? std::format("{:.0f}", (std::min)(v.frame, end)) : std::format("{:g}", std::round(v.frame * 10.0f) / 10.0f);
        const f32 atW = m_ui.textWidth(at) + 10.0f * s;
        dl.rectFilled({ nowX - atW * 0.5f, ruler.y, atW, ruler.h - 6.0f * s }, v.loose ? rgba(200, 80, 60) : st.accent);
        m_ui.drawText(dl, { nowX - atW * 0.5f + 5.0f * s, ruler.y + 1.0f * s }, at, rgba(255, 255, 255));
        dl.popClip();
        m_ui.drawText(dl, { area.x + 6.0f * s, ruler.y + 3.0f * s }, v.loose ? "Pose has no key yet" : std::format("{:.2f} s", (std::min)(v.frame, end) / v.source.rate), v.loose ? rgba(255, 140, 110) : st.textDim);
        dl.line({ area.x, ruler.bottom() }, { area.right(), ruler.bottom() }, st.border);
        dl.line({ area.x, pinned.bottom() }, { area.right(), pinned.bottom() }, st.border);
        dl.line({ ruler.x, area.y }, { ruler.x, area.bottom() }, st.border);
        dl.rect(area, st.border);
        dl.popClip();

        drawClipSide(wide ? Rect{ side.x, side.y, side.w * 0.5f, side.h } : side, wide, *skel);
    }

    // ---- the clip and what is selected in it ---------------------------------------------------------------------------------------
    void EditorApp::drawClipSide(const Rect& side, bool wide, const content::SkeletonAsset& skel)
    {
        ClipView& v = m_clip;
        const ui::Style& st = m_ui.style();
        m_ui.beginPanel("##clipSide", side, true, st.panelBg);
        const f32 whole = m_ui.availableWidth(), half = (whole - st.itemSpacing) * 0.5f;
        const auto change = [&](auto&& fn) { if (changeClip()) { fn(); clipChanged(); } };
        const i32 now = static_cast<i32>(std::lround((std::min)(v.frame, static_cast<f32>(v.source.frames))));

        // ---- the selected keys ----
        if (!v.selected.empty())
        {
            m_ui.heading(std::format("{} Key{}", v.selected.size(), v.selected.size() == 1 ? "" : "s"));
            i32 ease = static_cast<i32>(easeOf(v.source, *v.selected.begin()));
            if (m_ui.combo("Ease##clip", ease, kEases)) change([&] { anim::easeKeys(v.source, v.selected, static_cast<KeyEase>(ease)); });
            m_ui.tooltip("Smooth goes through without stopping and never swings past its neighbours. Flat comes to rest for a moment. Linear goes straight. Hold stays until the next key.");
            if (v.selected.size() == 1)
            {
                const KeyRef k = *v.selected.begin();
                if (const auto* keys = numbersOf(v.source, k.kind, k.row))
                    for (const auto& x : *keys)
                        if (x.frame == k.frame)
                        {
                            f32 value = x.value;
                            if (m_ui.dragFloat("Value##clip", value, 0.01f)) change([&] { anim::keyNumber(v.source, k.kind, k.row, k.frame, value); });
                            break;
                        }
                if (k.kind == RowKind::Event)
                    for (const auto& e : v.source.events)
                        if (e.name == k.row && e.frame == k.frame)
                        {
                            f32 value = e.value;
                            if (m_ui.dragFloat("Value##clip", value, 0.01f)) change([&] { anim::keyNumber(v.source, k.kind, k.row, k.frame, value); });
                            break;
                        }
            }
            m_ui.spacing();
        }

        // ---- the selected bone, in numbers ----
        if (m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < skel.bones.size() && v.pose.boneCount() == skel.bones.size())
        {
            const usize b = static_cast<usize>(m_selectedBone);
            m_ui.heading(skel.bones[b].name);
            const Quat rest = skel.bones[b].restRotation;
            anim::Pose p = v.pose;
            Vec3 turn = (rest.conjugate() * p.rotations[b]).toEulerDegrees(), place = p.positions[b] - skel.bones[b].restPosition;
            bool changed = m_ui.dragFloat3("Turn (deg)##clip", turn, 0.5f);
            m_ui.tooltip("From its rest pose, around its own axes.");
            if (changed) p.rotations[b] = (rest * Quat::fromEulerDegrees(turn)).normalized();
            if (Vec3 at = static_cast<usize>(m_selectedBone) < v.model.size() ? v.model[b].getTranslation() : Vec3{}; m_ui.dragFloat3("Place (m)##clip", at, 0.002f))
            {
                if (!v.held) { v.start = v.pose; v.held = true; v.playing = false; v.frame = static_cast<f32>(now); }
                anim::Pose q = v.start;
                const anim::RigHandle* handle = clipControl(m_selectedBone);
                if (handle ? anim::moveHandle(skel, v.limbs, *handle, q, at, v.feetStay) : anim::pullBone(skel, v.limbs, q, m_selectedBone, at, v.feetStay)) { anim::keepHeld(skel, v.source, v.frame, q, m_selectedBone); setClipPose(q, v.start, m_selectedBone); }
                else notify("This bone hangs directly on the body: turn it instead");
                p = v.pose;
            }
            m_ui.tooltip("Where it is, seen from the character. A hand or foot takes its limb along; the hips move the body.");
            if (m_ui.dragFloat3("Move (m)##clip", place, 0.002f)) { p.positions[b] = skel.bones[b].restPosition + place; changed = true; }
            if (changed)
            {
                if (!v.held) { v.start = v.pose; v.held = true; v.playing = false; v.frame = static_cast<f32>(now); }
                anim::keepHeld(skel, v.source, v.frame, p, m_selectedBone);
                setClipPose(p, v.start, m_selectedBone);
            }
            bool limb = false;
            for (i32 k = 0; k < 4; ++k) limb |= anim::limbOf(v.limbs, k).end == m_selectedBone;
            if (limb)  // T22.3
            {
                const std::string& bone = skel.bones[b].name;
                bool held = anim::holdAt(v.source, bone, static_cast<f32>(now)) > 0.5f;
                if (m_ui.checkbox("Held##clip", held)) holdClipLimb();
                m_ui.tooltip("From this frame on it stays where it is put, whatever the body does, until it is let go at a later frame (H).");
                if (const ClipSource::Handle* h = anim::handleOf(v.source, bone); h && held)
                {
                    std::vector<std::string> names{ "Character", "Ground" }, bones{ "", anim::kFollowsGround };
                    for (const anim::RigHandle& c : anim::controlRig(skel, v.limbs, m_assets->rig(v.limbsOf))) if (c.bone != m_selectedBone && c.kind != anim::HandleKind::Bend) { names.push_back(skel.bones[static_cast<usize>(c.bone)].name); bones.push_back(names.back()); }
                    i32 with = static_cast<i32>(std::find(bones.begin(), bones.end(), h->follows) - bones.begin());
                    if (with == static_cast<i32>(bones.size())) { names.push_back(h->follows); bones.push_back(h->follows); }
                    if (m_ui.combo("Goes With##clip", with, names))
                    {
                        ClipSource next = v.source;
                        if (anim::followWith(next, skel, bone, bones[static_cast<usize>(with)])) change([&] { v.source = std::move(next); });
                        else notify(std::format("{} moves together with {} already", names[static_cast<usize>(with)], bone));
                    }
                    m_ui.tooltip("What its place belongs to. The other hand: both hold one thing. Ground: a foot stands still while the character travels.");
                    h = anim::handleOf(v.source, bone);
                    if (f32 swing = h ? anim::valueAt(h->bends, static_cast<f32>(now), v.source) : 0.0f; h && m_ui.dragFloat("Elbow, Knee (deg)##clip", swing, 0.5f)) change([&] { anim::keyBend(v.source, bone, now, swing); });
                    m_ui.tooltip("Swings the elbow or knee around the limb. Its ring in the viewport does the same.");
                }
            }
            if (v.curves) m_ui.checkbox("Place Curves##clip", v.showPlaces);
            m_ui.spacing();
        }

        // ---- the clip ----
        const content::AnimClipAsset* clip = m_assets->animClip(v.id);
        const auto theClip = [&] {
            m_ui.heading("Animation");
            if (std::string name = clip->name; m_ui.inputText("Name##clip", name) && !name.empty() && name != clip->name)  // the file keeps its own, so that nothing that uses it gets lost
            {
                if (changeClip()) { m_assets->editAnimClip(v.id)->name = name; clip = m_assets->animClip(v.id); }
            }
            i32 frames = v.source.frames;
            if (m_ui.dragInt("Frames##clip", frames, 0.3f, 1, 5000) && frames != v.source.frames)
                change([&] {
                    v.source = v.undo.back();  // keys that a shorter clip cuts off come back when it is pulled longer again
                    KeySet out;
                    for (const KeyRef& k : anim::allKeys(v.source)) if (k.frame > frames) out.insert(k);
                    anim::removeKeys(v.source, out);
                    v.source.frames = frames; });
            m_ui.tooltip("Its length. Keys behind the end are removed; Stretch keeps them all.");
            if (bool loop = v.source.looping; m_ui.checkbox("Loop##clip", loop)) change([&] { v.source.looping = loop; });
            m_ui.tooltip("The last key leads on to the first one.");
            if (m_ui.button("Second Half Mirrored##clip", { whole, 0 })) change([&] { anim::mirrorHalf(v.source, skel, v.mirror); });
            m_ui.tooltip("For walking and running: make one step in the first half, the other foot's step is made from it.");
            if (bool goes = v.source.rootMotion; m_ui.checkbox("Travels##clip", goes)) change([&] { v.source.rootMotion = goes; });
            m_ui.tooltip("The character goes along as far as Travel says each time the animation plays once. Keys are set in place.");
            if (v.source.rootMotion)
            {
                if (Vec3 way = v.source.travel; m_ui.dragFloat3("Travel (m)##clip", way, 0.005f)) change([&] { v.source.travel = way; });
                if (!v.open && (v.slideVersion != v.version || v.slideOf != v.id))
                {
                    v.slideVersion = v.version;
                    v.slideOf = v.id;
                    v.slide = anim::measureFootSliding(skel, anim::suggestBoneMap(skel), *m_assets->animClip(v.id));
                }
                m_ui.textDim(std::format("{:.2f} m/s", v.source.travel.length() * v.source.rate / static_cast<f32>(v.source.frames)));
                if (v.slide.plantedStepCount)
                {
                    m_ui.textDim(std::format("Feet slide {:.1f} cm per step", v.slide.meanSlideMetersPerStep * 100.0f));
                    m_ui.tooltip("How far a foot moves over the ground while it stands on it, on average. Change Travel, or the feet's places, until it is near 0.");
                }
                m_ui.checkbox("Ground##clip", v.ground);
            }
            if (m_ui.dragInt("Stretch to##clip", v.stretchTo, 0.3f, 1, 5000)) {}
            if (m_ui.button(std::format("Stretch to {} Frames##clip", v.stretchTo), { whole, 0 })) { change([&] { anim::stretch(v.source, v.stretchTo); }); v.fit = true; }
            if (f32 rate = v.source.rate; m_ui.dragFloat("Frame Rate##clip", rate, 0.2f, 1.0f, 120.0f, "{:.0f}")) change([&] { v.source.rate = rate; });
            m_ui.combo("Play Speed##clip", v.speed, kSpeeds);
            m_ui.checkbox("List All Bones##clip", v.everyBone);
            if (auto* sk = m_scene.registry().tryGet<SkinnedMeshComponent>(v.entity); sk && (sk->clip.id != v.id || sk->useAnimGraph))
            {
                if (m_ui.button("Play on this Character##clip", { whole, 0 })) { beginEdit("Character Animation"); for (const EntityId e : clipSkins()) { auto& k = m_scene.registry().get<SkinnedMeshComponent>(e); k.clip.id = v.id; k.useAnimGraph = false; k.playing = true; k.animTime = 0.0f; } notify(std::format("{} plays {}", m_scene.name(v.entity), clip->name)); }
                m_ui.tooltip("It plays this animation all the time, in place of its graph. To play it once, use the action \"Play Animation\" in a logic graph.");
            }
        };

        // ---- more rows ----
        const auto moreRows = [&] {
            m_ui.spacing();
            drawClipPoses(whole);
            m_ui.heading("Add at this Frame");
            m_ui.inputText("Event##clipNew", v.eventName);
            if (!v.eventName.empty() && m_ui.button("Add Event##clip", { whole, 0 })) change([&] { anim::keyNumber(v.source, RowKind::Event, v.eventName, now, 1.0f); v.selected = { { RowKind::Event, v.eventName, now } }; });
            m_ui.tooltip("Sounds, steps, blows and logic graphs hear it by its name.");
            m_ui.inputText("Property##clipNew", v.curveName);
            m_ui.tooltip("A number the animation changes while a game runs: \"Light.intensity\", \"Transform.scale.y\", or \"Lantern/Light.intensity\" for something below the character. A name without a point is a curve for scripts.");
            if (!v.curveName.empty())
            {
                const std::string wrong = v.curveName.find('.') == std::string::npos ? std::string() : anim::checkProperty(v.curveName);
                if (!wrong.empty()) m_ui.textWrapped(wrong, rgba(245, 150, 120));
                else if (m_ui.button("Add Property Key##clip", { whole, 0 }))
                    change([&] { const auto* had = numbersOf(v.source, RowKind::Curve, v.curveName); anim::keyNumber(v.source, RowKind::Curve, v.curveName, now, had ? anim::valueAt(*had, static_cast<f32>(now), v.source) : 1.0f); v.selected = { { RowKind::Curve, v.curveName, now } }; v.rowKind = RowKind::Curve; v.rowName = v.curveName; });
            }
            const auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(v.entity);
            if (const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr; mesh && !mesh->morphs.empty())
            {
                std::vector<std::string> names;
                for (const auto& m : mesh->morphs) names.push_back(m.name);
                v.morph = std::clamp(v.morph, 0, static_cast<i32>(names.size()) - 1);
                m_ui.combo("Expression##clipNew", v.morph, names);
                if (m_ui.button("Add Expression Key##clip", { whole, 0 }))
                    change([&] { const std::string& n = names[static_cast<usize>(v.morph)]; const auto* had = numbersOf(v.source, RowKind::Morph, n); anim::keyNumber(v.source, RowKind::Morph, n, now, had ? anim::valueAt(*had, static_cast<f32>(now), v.source) : 1.0f); v.selected = { { RowKind::Morph, n, now } }; v.rowKind = RowKind::Morph; v.rowName = n; });
            }
        };
        if (wide)
        {
            moreRows();
            m_ui.endPanel();
            m_ui.beginPanel("##clipSide2", { side.right(), side.y, side.w, side.h }, true, st.panelBg);
            theClip();
        }
        else { theClip(); moreRows(); }
        m_ui.spacing();
        if (m_ui.button("Undo##clip", { half, 0 })) undoClip(false);
        m_ui.sameLine();
        if (m_ui.button("Redo##clip", { half, 0 })) undoClip(true);
        m_ui.endPanel();
    }
}
