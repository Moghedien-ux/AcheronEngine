// T25.3: building levels in the viewport. Several things selected at once, groups and layers, snapping and surfaces, block-out
// shapes with sides to pull, curves to draw, a brush for plants. Docs/Gameplay/Phase25.md.
#include "EditorApp.h"
#include "EditorMath.h"
#include <Acheron/World/Foliage.h>
#include <Acheron/World/TreeGenerator.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <map>

namespace acheron::editor
{
    using namespace acheron::world;
    using ui::Rect;
    using ui::rgba;

    // =================================================================================
    // Selection, groups, layers
    // =================================================================================
    bool EditorApp::isSelected(EntityId e) const
    {
        return m_scene.isValid(e) && (e == m_selected || (!m_also.empty() && std::ranges::find(m_also, m_scene.uuid(e)) != m_also.end()));
    }

    std::vector<EntityId> EditorApp::selection() const  // the leading one last
    {
        std::vector<EntityId> out;
        for (const u64 id : m_also) if (const EntityId e = m_scene.findByUuid(id); m_scene.isValid(e) && e != m_selected) out.push_back(e);
        if (m_scene.isValid(m_selected)) out.push_back(m_selected);
        return out;
    }

    void EditorApp::selectAll(std::span<const EntityId> list)  // without those that are below another one of them
    {
        std::vector<EntityId> kept;
        for (const EntityId e : list)
            if (m_scene.isValid(e) && std::ranges::none_of(list, [&](EntityId o) { return m_scene.isValid(o) && m_scene.isAncestor(o, e); })) kept.push_back(e);
        select(kept.empty() ? ecs::kNullEntity : kept.back());
        for (usize i = 0; i + 1 < kept.size(); ++i) m_also.push_back(m_scene.uuid(kept[i]));
    }

    void EditorApp::selectMore(EntityId e)
    {
        if (!m_scene.isValid(e)) return;
        std::vector<EntityId> now = selection();
        if (isSelected(e)) std::erase(now, e);
        else
        {
            std::erase_if(now, [&](EntityId o) { return m_scene.isAncestor(o, e) || m_scene.isAncestor(e, o); });
            now.push_back(e);
        }
        selectAll(now);
    }

    bool EditorApp::stateAbove(EntityId e, bool EditorStateComponent::* flag) const
    {
        for (; m_scene.isValid(e); e = m_scene.parentOf(e))
            if (const auto* s = m_scene.registry().tryGet<EditorStateComponent>(e); s && s->*flag) return true;
        return false;
    }

    // What a click in the viewport means: the group first, then what is in it.
    EntityId EditorApp::pickable(EntityId e) const
    {
        if (!m_scene.isValid(e) || stateAbove(e, &EditorStateComponent::locked)) return ecs::kNullEntity;
        EntityId group = ecs::kNullEntity;
        // T25.4: what belongs to another level is not picked by itself.
        for (EntityId x = e, p = m_scene.parentOf(e); m_scene.isValid(p); x = p, p = m_scene.parentOf(p))
            if (m_scene.registry().has<StreamedComponent>(x) && m_scene.registry().has<LevelPartComponent>(p)) e = p;
        for (EntityId p = m_scene.parentOf(e); m_scene.isValid(p); p = m_scene.parentOf(p))
        {
            if (m_stage && p == m_stage->draft.root(m_scene)) break;
            const auto* s = m_scene.registry().tryGet<EditorStateComponent>(p);
            if ((s && s->group) || m_scene.registry().has<LevelPartComponent>(p) || m_scene.registry().has<SplineComponent>(p) || m_scene.registry().has<entity::ClassInstanceComponent>(p)) group = p;
        }
        return m_scene.isValid(group) && group != m_selected && !m_scene.isAncestor(group, m_selected) ? group : e;
    }

    EditorStateComponent& EditorApp::editorState(EntityId e)
    {
        if (!m_scene.registry().has<EditorStateComponent>(e)) m_scene.registry().emplace<EditorStateComponent>(e);
        return m_scene.registry().get<EditorStateComponent>(e);
    }

    void EditorApp::applyEditorState()
    {
        if (m_make.stateRevision == m_scene.revision() && m_make.statePlaying == m_playing) return;
        m_make.stateRevision = m_scene.revision();
        m_make.statePlaying  = m_playing;
        ecs::Registry& reg = m_scene.registry();
        bool any = false;
        reg.each<EditorStateComponent>([&](EntityId, const EditorStateComponent& s) { any |= s.hidden; });
        any &= !m_playing;
        if (!any && !m_make.anyHidden) return;
        m_make.anyHidden = any;
        reg.each<MeshRendererComponent>([&](EntityId e, MeshRendererComponent& mr) { mr.hiddenHere = any && stateAbove(e, &EditorStateComponent::hidden); });
        reg.each<FoliageComponent>([&](EntityId e, FoliageComponent& fc) { fc.hiddenHere = any && stateAbove(e, &EditorStateComponent::hidden); });
    }

    void EditorApp::groupSelection()
    {
        const std::vector<EntityId> list = selection();
        if (list.empty() || (m_stage && isSelected(m_stage->draft.root(m_scene)))) return;
        beginEdit("Group");
        AABB box{};
        for (const EntityId e : list) if (const AABB b = boundsBelow(e); b.isValid()) box.expand(b); else box.expand(m_scene.transform(e).world.getTranslation());
        const EntityId parent = m_scene.parentOf(list.front());
        const bool same = std::ranges::all_of(list, [&](EntityId e) { return m_scene.parentOf(e) == parent; });
        const EntityId g = m_scene.createEntity("Group", same ? parent : ecs::kNullEntity);
        editorState(g).group = true;
        m_scene.updateTransforms();
        m_scene.setWorldTransform(g, Mat4::translation({ box.center().x, box.min.y, box.center().z }));
        for (const EntityId e : list) m_scene.setParent(e, g, true);
        m_scene.updateTransforms();
        select(g);
        notify(std::format("Grouped {}", list.size()));
    }

    void EditorApp::ungroupSelection()
    {
        std::vector<EntityId> freed;
        for (const EntityId g : selection())
        {
            const auto* s = m_scene.registry().tryGet<EditorStateComponent>(g);
            if (!s || !s->group) continue;
            beginEdit("Ungroup");
            const std::vector<EntityId> inside = m_scene.childrenOf(g);
            for (const EntityId e : inside) { m_scene.setParent(e, m_scene.parentOf(g), true); freed.push_back(e); }
            m_scene.destroyEntity(g);
        }
        if (freed.empty()) return;
        m_scene.updateTransforms();
        selectAll(freed);
    }

    void EditorApp::hideSelection()
    {
        const std::vector<EntityId> list = selection();
        if (list.empty()) return;
        beginEdit("Hide");
        const bool hide = !editorState(list.back()).hidden;
        for (const EntityId e : list) editorState(e).hidden = hide;
    }

    void EditorApp::drawLayers()
    {
        struct Layer { std::vector<EntityId> on; bool hidden{ true }, locked{ true }; };
        std::map<std::string, Layer> layers;
        m_scene.registry().each<EditorStateComponent>([&](EntityId e, const EditorStateComponent& s) {
            if (s.layer.empty()) return;
            Layer& l = layers[s.layer];
            l.on.push_back(e);
            l.hidden &= s.hidden;
            l.locked &= s.locked;
        });
        const std::vector<EntityId> chosen = selection();
        if (layers.empty() && chosen.size() < 2) return;
        if (!m_ui.collapsingHeader("Layers##layers", true)) return;
        for (auto& [name, l] : layers)
        {
            m_ui.pushId(name);
            if (m_ui.iconButton("##eye", ui::Icon::Eye, !l.hidden, "Show or hide what is on this layer, in the editor only"))
            {
                beginEdit("Layer");
                for (const EntityId e : l.on) editorState(e).hidden = !l.hidden;
            }
            m_ui.sameLine(2);
            if (m_ui.iconButton("##lock", ui::Icon::Lock, l.locked, "Locked: cannot be picked in the viewport"))
            {
                beginEdit("Layer");
                for (const EntityId e : l.on) editorState(e).locked = !l.locked;
            }
            m_ui.sameLine(2);
            if (m_ui.iconButton("##pick", ui::Icon::ArrowRight, false, std::format("Select all {} on it", l.on.size()))) selectAll(l.on);
            m_ui.sameLine(2);
            if (m_ui.iconButton("##put", ui::Icon::Plus, false, "Put the selection on it") && !chosen.empty())
            {
                beginEdit("Layer");
                for (const EntityId e : chosen) editorState(e).layer = name;
            }
            m_ui.sameLine(4);
            std::string now = name;
            if (m_ui.inputText("##name", now, true))  // an empty name: the layer is gone, what was on it stays
            {
                beginEdit("Rename Layer");
                for (const EntityId e : l.on) editorState(e).layer = now;
            }
            m_ui.popId();
        }
        if (!chosen.empty() && m_ui.button("New Layer from Selection", { m_ui.availableWidth(), 0 }))
        {
            beginEdit("New Layer");
            u32 n = 1;
            while (layers.contains(std::format("Layer {}", n))) ++n;
            for (const EntityId e : chosen) editorState(e).layer = std::format("Layer {}", n);
        }
        m_ui.spacing();
    }

    // The eye at the end of a row of the Outliner; true: the mouse is on it.
    bool EditorApp::outlinerEye(EntityId e, const ui::ItemState& row)
    {
        const auto* s = m_scene.registry().tryGet<EditorStateComponent>(e);
        const bool hidden = s && s->hidden, locked = s && s->locked;
        const f32 h = row.rect.h;
        const Rect eye{ row.rect.right() - h, row.rect.y, h, h };
        const platform::InputState& in = m_window->input();
        const bool on = row.hovered && eye.contains(in.mouseX, in.mouseY);
        if (locked) m_ui.icon(ui::Icon::Lock, { eye.x - h, eye.y, h, h }, m_ui.style().textDim);
        if (hidden || row.hovered) m_ui.icon(ui::Icon::Eye, eye, hidden ? rgba(235, 150, 60) : (on ? m_ui.style().text : m_ui.style().textDim));
        if (on && in.mousePressed[0])
        {
            beginEdit("Hide");
            editorState(e).hidden = !hidden;
        }
        return on;
    }

    // =================================================================================
    // Surfaces
    // =================================================================================
    AABB EditorApp::boundsBelow(EntityId e) const  // in the world, of the entity and what belongs to it
    {
        AABB box{};
        const ecs::Registry& reg = m_scene.registry();
        std::vector<EntityId> todo{ e };
        while (!todo.empty())
        {
            const EntityId at = todo.back();
            todo.pop_back();
            if (!m_scene.isValid(at)) continue;
            if (const auto* mr = reg.tryGet<MeshRendererComponent>(at); mr && mr->visible)
                if (const content::MeshAsset* mesh = m_assets->mesh(mr->mesh.id)) box.expand(mesh->bounds.transformed(reg.get<TransformComponent>(at).world));
            for (const EntityId c : m_scene.childrenOf(at)) todo.push_back(c);
        }
        return box;
    }

    const SurfaceRays& EditorApp::surfaces()
    {
        // During a stroke the scene changes with every frame, but not what the brush lands on.
        if (!m_make.rays || (m_make.raysRevision != m_scene.revision() && !m_make.stroke))
        {
            m_make.rays         = std::make_unique<SurfaceRays>(m_scene);
            m_make.raysRevision = m_scene.revision();
        }
        return *m_make.rays;
    }

    namespace
    {
        // How far the pivot has to stay off a surface with the normal `n` for the box to touch it
        f32 standOff(const AABB& box, const Vec3& pivot, const Vec3& n)
        {
            if (!box.isValid()) return 0.0f;
            const Vec3 low = pivot - box.min, high = pivot - box.max;
            return (std::max)(low.x * n.x, high.x * n.x) + (std::max)(low.y * n.y, high.y * n.y) + (std::max)(low.z * n.z, high.z * n.z);
        }
        f32 chanceOf(u32& state) { state = state * 1664525u + 1013904223u; return static_cast<f32>(state >> 8) / 16777216.0f; }
        f32 toStep(f32 v, f32 step) { return step > 1e-6f ? std::round(v / step) * step : v; }
        Quat upTo(const Vec3& from, const Vec3& to)
        {
            const Vec3 axis = Vec3::cross(from, to);
            const f32 c = std::clamp(Vec3::dot(from, to), -1.0f, 1.0f);
            if (axis.lengthSq() < 1e-10f) return c > 0.0f ? Quat::identity() : Quat::fromAxisAngle({ 1, 0, 0 }, kPi);
            return Quat::fromAxisAngle(axis.normalized(), std::acos(c));
        }
    }

    // A new thing: onto the surface at that place of the viewport; the middle of the view when x < 0.
    void EditorApp::placeNew(EntityId e, f32 x, f32 y)
    {
        m_scene.updateTransforms();
        const u32 idx = x < 0.0f ? 0u : m_activeViewport;
        const ViewportPane& pane = m_viewports[idx];
        Vec3 from = pane.camera.position.toFloat(), way = pane.camera.forward();
        if (x >= 0.0f) (void)screenRay(idx, x, y, from, way);
        const bool built = m_scene.registry().has<BlockComponent>(e) || m_scene.registry().has<SplineComponent>(e);  // the mesh comes later; they stand on their origin
        const AABB box = built ? AABB{} : boundsBelow(e);
        const EntityId without[] = { e };
        const SurfaceRays rays(m_scene, without);
        const DVec3 eye = x < 0.0f ? pane.camera.position : DVec3(from);
        const Vec3 pivot = m_scene.transform(e).world.getTranslation();
        SurfaceHit hit;
        bool on = rays.cast(eye, way, x < 0.0f ? 40.0f : 5000.0f, hit);
        if (!on && way.y < -1e-3f && -eye.y / way.y > 0.0 && -eye.y / way.y < (x < 0.0f ? 40.0 : 5000.0))  // the ground of an empty scene
        {
            hit = { ecs::kNullEntity, eye + DVec3(way) * (-eye.y / way.y), { 0, 1, 0 }, static_cast<f32>(-eye.y / way.y) };
            on  = true;
        }
        if (on && (box.isValid() || built || x >= 0.0f)) m_scene.transform(e).position = hit.point + DVec3(hit.normal) * static_cast<f64>(standOff(box, pivot, hit.normal));
        else m_scene.transform(e).position = eye + DVec3(way) * static_cast<f64>(on ? (std::min)(6.0f, hit.distance * 0.8f) : 6.0f);
        m_scene.updateTransforms();
    }

    DVec3 EditorApp::placeBelow(u32 idx, f32 x, f32 y)
    {
        const EditorCamera& cam = m_viewports[idx].camera;
        Vec3 from{}, way{};
        SurfaceHit hit;
        if (!screenRay(idx, x, y, from, way)) return cam.position + DVec3(cam.forward() * 6.0f);
        if (surfaces().cast(DVec3(from), way, 5000.0f, hit)) return hit.point;
        if (way.y < -1e-3f && from.y > 0.0f) return DVec3(from + way * (-from.y / way.y));
        return DVec3(from + way * 6.0f);
    }

    void EditorApp::dropSelection()
    {
        const std::vector<EntityId> list = selection();
        if (list.empty()) return;
        beginEdit("Drop");
        const SurfaceRays rays(m_scene, list);
        for (const EntityId e : list)
        {
            AABB box = boundsBelow(e);
            const DVec3 at = m_scene.transform(e).worldPosition;
            if (!box.isValid() || m_scene.registry().has<SplineComponent>(e)) { box = {}; box.expand(at.toFloat()); }
            const Vec3 c = box.center(), x = box.extents() * 0.8f;
            f64 best = -1e30;
            SurfaceHit hit;
            for (const Vec2& p : { Vec2{ 0, 0 }, Vec2{ 1, 1 }, Vec2{ -1, 1 }, Vec2{ 1, -1 }, Vec2{ -1, -1 } })
                if (rays.cast({ c.x + p.x * x.x, box.max.y + 0.01, c.z + p.y * x.z }, { 0, -1, 0 }, 5000.0f, hit)) best = (std::max)(best, hit.point.y);
            if (best < -1e29) continue;
            m_scene.setWorldTransform(e, m_scene.transform(e).world * Mat4::translation({ 0, static_cast<f32>(best) - box.min.y, 0 }));
        }
        m_scene.updateTransforms();
    }

    // =================================================================================
    // The gizmo: what is needed for several things, surfaces and neighbours
    // =================================================================================
    void EditorApp::beginMove()
    {
        const std::vector<EntityId> list = selection();
        m_make.others.clear();
        for (const EntityId e : list) if (e != m_selected) m_make.others.push_back({ m_scene.uuid(e), m_scene.transform(e).world, m_scene.transform(e).scale });
        m_make.moved = {};
        for (const EntityId e : list) m_make.moved.expand(boundsBelow(e));
        m_make.lead  = boundsBelow(m_selected);
        m_make.dragRays.reset();
        if (m_gizmoMode == GizmoMode::Translate && m_gizmoDragAxis == 3) m_make.dragRays = std::make_unique<SurfaceRays>(m_scene, list);
        m_make.things.clear();
        if (!m_make.toThings || m_gizmoMode != GizmoMode::Translate || !m_make.moved.isValid()) return;
        const Vec3 near_ = m_make.moved.center();
        m_scene.registry().each<MeshRendererComponent, TransformComponent>([&](EntityId e, const MeshRendererComponent& mr, const TransformComponent& t) {
            if (!mr.visible || mr.hiddenHere) return;
            for (const EntityId s : list) if (s == e || m_scene.isAncestor(s, e)) return;
            if (const content::MeshAsset* mesh = m_assets->mesh(mr.mesh.id))
                if (const AABB b = mesh->bounds.transformed(t.world); (b.center() - near_).length() < 100.0f + b.extents().length()) m_make.things.push_back(b);
        });
    }

    // Along a world axis: the sides of the selection meet those of its neighbours when they come close.
    f32 EditorApp::snapToThings(const Vec3& axis, f32 delta, f32 reach) const
    {
        i32 a = -1;
        for (i32 i = 0; i < 3; ++i) if (std::abs(axis[i]) > 0.999f) a = i;
        if (a < 0) return delta;
        const f32 along = delta * axis[a];
        const AABB& m = m_make.moved;
        f32 best = reach, out = along;
        for (const AABB& t : m_make.things)
        {
            bool beside = true;
            for (i32 i = 0; i < 3; ++i) if (i != a && (m.min[i] > t.max[i] + 1.0f || m.max[i] < t.min[i] - 1.0f)) beside = false;
            if (!beside) continue;
            for (const f32 to : { t.min[a] - m.max[a], t.max[a] - m.min[a], t.min[a] - m.min[a], t.max[a] - m.max[a] })
                if (std::abs(to - along) < best) { best = std::abs(to - along); out = to; }
        }
        return out * axis[a];
    }

    void EditorApp::moveSelected(const Mat4& how)
    {
        m_scene.setWorldTransform(m_selected, m_dragStartWorld * how);
        for (const auto& o : m_make.others) if (const EntityId e = m_scene.findByUuid(o.uuid); m_scene.isValid(e)) m_scene.setWorldTransform(e, o.world * how);
    }

    // The middle of the move gizmo: over the surfaces below the mouse
    bool EditorApp::moveOverSurface(const Vec3& from, const Vec3& way, bool steps)
    {
        SurfaceHit hit;
        if (!m_make.dragRays || !m_make.dragRays->cast(DVec3(from), way, 5000.0f, hit)) return false;
        const Vec3 start = m_dragStartWorld.getTranslation();
        if (steps && hit.normal.y > 0.7f)
        {
            hit.point.x = toStep(static_cast<f32>(hit.point.x), m_make.moveStep);
            hit.point.z = toStep(static_cast<f32>(hit.point.z), m_make.moveStep);
        }
        Mat4 turn{};
        f32 off = standOff(m_make.lead, start, hit.normal);
        if (m_make.turnToSurface)
        {
            const Vec3 up = rowAxis(m_dragStartWorld, 1);
            turn = Mat4::rotation(upTo(up, hit.normal));
            off  = standOff(m_make.lead, start, up);
        }
        moveSelected(Mat4::translation(-start) * turn * Mat4::translation(hit.point.toFloat() + hit.normal * off));
        return true;
    }

    // =================================================================================
    // Sides of blocks
    // =================================================================================
    bool EditorApp::pullBlock(u32 idx, bool hovered)  // true: the mouse is busy with a side
    {
        const platform::InputState& in = m_window->input();
        auto* b = m_scene.isValid(m_selected) && m_also.empty() && !m_playing && m_rightTab != kRigTab ? m_scene.registry().tryGet<BlockComponent>(m_selected) : nullptr;
        if (!b || m_flying || m_gizmoDragAxis >= 0 || m_make.painting) { m_make.side = m_make.sideHover = -1; return false; }
        const TransformComponent& t = m_scene.transform(m_selected);
        const auto middle = [&](i32 side) { const Vec3 s = b->size; const f32 to = side & 1 ? 1.0f : -1.0f; return side / 2 == 0 ? Vec3{ s.x * 0.5f * to, s.y * 0.5f, 0 } : side / 2 == 1 ? Vec3{ 0, side & 1 ? s.y : 0.0f, 0 } : Vec3{ 0, s.y * 0.5f, s.z * 0.5f * to }; };
        const EditorCamera& cam = m_viewports[idx].camera;
        Vec3 from{}, way{};
        if (!screenRay(idx, in.mouseX, in.mouseY, from, way)) return false;

        if (m_make.side < 0)
        {
            m_make.sideHover = -1;
            f32 best = 8.0f * m_ui.style().scale;
            for (i32 i = 0; i < 6; ++i)
            {
                Vec2 s{};
                const Vec3 p = t.world.transformPoint(middle(i));
                if (!worldToScreen(idx, p, s)) continue;
                if (!m_options.uiScript.empty()) m_ui.mark(std::format("side:{}", i), { s.x - 1, s.y - 1, 2, 2 });
                if (const f32 d = (s - Vec2{ in.mouseX, in.mouseY }).length(); hovered && m_gizmoHoverAxis < 0 && d < best) { best = d; m_make.sideHover = i; }
            }
            if (m_make.sideHover >= 0 && in.mousePressed[0] && !in.alt)
            {
                m_make.side      = m_make.sideHover;
                m_make.sideAt    = t.world.transformPoint(middle(m_make.side));
                m_make.sideWay   = rowAxis(t.world, m_make.side / 2) * (m_make.side & 1 ? 1.0f : -1.0f);
                m_make.sideSize  = b->size;
                m_make.sideWorld = t.world;
                m_make.sideKids.clear();
                for (const EntityId c : m_scene.childrenOf(m_selected)) m_make.sideKids.push_back({ m_scene.uuid(c), m_scene.transform(c).position });
                m_clickPending = false;
                (void)closestOnAxis(m_make.sideAt, m_make.sideWay, from, way, m_make.sideFrom);
            }
        }
        else if (!in.mouseDown[0]) m_make.side = -1;
        else if (f32 to = 0.0f; closestOnAxis(m_make.sideAt, m_make.sideWay, from, way, to))
        {
            const i32 a = m_make.side / 2;
            const Vec3 row = m_make.sideWorld.transformVector({ a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f });
            f32 size = m_make.sideSize[a] + (to - m_make.sideFrom) / (std::max)(row.length(), 1e-4f);
            if (m_snap || in.ctrl) size = toStep(size, m_make.moveStep * 0.5f);
            size = (std::max)(size, 0.05f);
            const f32 grown = size - m_make.sideSize[a], sign = m_make.side & 1 ? 1.0f : -1.0f;
            b->size[a] = size;
            Vec3 shift{};  // of the origin, so that the other side stays
            shift[a] = a == 1 ? (sign > 0.0f ? 0.0f : -grown) : grown * 0.5f * sign;
            m_scene.setWorldTransform(m_selected, m_make.sideWorld * Mat4::translation(m_make.sideWorld.transformVector(shift)));
            for (const auto& [uuid, place] : m_make.sideKids)
                if (const EntityId c = m_scene.findByUuid(uuid); m_scene.isValid(c)) m_scene.transform(c).position = place - DVec3(shift);  // doors stay where they are
            m_scene.updateTransforms();
            beginEdit("Pull Side");
        }

        for (i32 i = 0; i < 6; ++i)
        {
            const Vec3 p = m_scene.transform(m_selected).world.transformPoint(middle(i));
            const f32 r = (p - cam.position.toFloat()).length() * 0.010f;
            const bool hot = i == m_make.side || i == m_make.sideHover;
            m_brushOverlay.circle(p, cam.right(), cam.up(), hot ? r * 1.4f : r, hot ? rgba(255, 230, 90) : rgba(255, 170, 60), true, 4);
        }
        return m_make.side >= 0 || m_make.sideHover >= 0;
    }

    // =================================================================================
    // Curves
    // =================================================================================
    EntityId EditorApp::addSplinePoint(EntityId spline, const DVec3& world, usize index)
    {
        const EntityId p = m_scene.createEntity(std::format("Point {}", m_scene.childrenOf(spline).size() + 1), spline);
        m_scene.registry().emplace<SplinePointComponent>(p);
        const TransformComponent& t = m_scene.transform(spline);
        m_scene.transform(p).position = DVec3(t.world.withTranslation({}).inverse().transformVector((world - t.worldPosition).toFloat()));
        m_scene.placeChild(p, index);
        m_scene.updateTransforms();
        return p;
    }

    bool EditorApp::drawSpline(u32 idx, bool hovered)  // true: the click is used up
    {
        const EntityId spline = m_scene.isValid(m_selected) && !m_playing ? splineAbove(m_scene, m_selected) : ecs::kNullEntity;
        const platform::InputState& in = m_window->input();
        if (!m_scene.isValid(spline)) { m_make.drawing = false; return false; }
        if (m_make.drawing && !m_ui.wantsKeyboard() && (in.pressed(VK_ESCAPE) || in.pressed(VK_RETURN))) m_make.drawing = false;
        if (!hovered || m_flying || in.alt) return false;
        const Vec2 mouse{ in.mouseX, in.mouseY };

        // A point below the mouse
        std::vector<EntityId> points;
        std::vector<usize> places;
        const std::vector<EntityId>& children = m_scene.childrenOf(spline);
        for (usize i = 0; i < children.size(); ++i) if (m_scene.registry().has<SplinePointComponent>(children[i])) { points.push_back(children[i]); places.push_back(i); }
        f32 best = 10.0f * m_ui.style().scale;
        EntityId on = ecs::kNullEntity;
        for (const EntityId p : points)
        {
            Vec2 s{};
            if (!worldToScreen(idx, m_scene.transform(p).world.getTranslation(), s)) continue;
            if (!m_options.uiScript.empty()) m_ui.mark("point:" + m_scene.name(p), { s.x - 1, s.y - 1, 2, 2 });
            if (const f32 d = (s - mouse).length(); d < best) { best = d; on = p; }
        }
        if (m_scene.isValid(on) && m_gizmoHoverAxis < 0)
        {
            const EditorCamera& cam = m_viewports[idx].camera;
            const Vec3 p = m_scene.transform(on).world.getTranslation();
            m_brushOverlay.circle(p, cam.right(), cam.up(), (p - cam.position.toFloat()).length() * 0.013f, rgba(255, 230, 90), true, 16);
            if (in.mousePressed[0]) { select(on); return true; }
            return true;
        }
        if (!m_make.drawing || m_gizmoHoverAxis >= 0) return false;

        Vec3 from{}, way{};
        if (!screenRay(idx, in.mouseX, in.mouseY, from, way)) return true;
        SurfaceHit hit;
        if (!surfaces().cast(DVec3(from), way, 5000.0f, hit))
        {
            Vec3 at{};
            if (!rayPlane(from, way, m_scene.transform(points.empty() ? spline : points.back()).world.getTranslation(), { 0, 1, 0 }, at)) return true;
            hit.point = DVec3(at);
        }
        // On the curve itself: a point between two others. Else after the last one.
        usize index = children.size();
        if (const SplineCurve c = splineOf(m_scene, spline); c.parts() > 0)
        {
            const Mat4& w = m_scene.transform(spline).world;
            f32 closest = 8.0f * m_ui.style().scale;
            Vec2 was{};
            bool had = worldToScreen(idx, w.transformPoint(c.at(0.0f).position), was);
            for (u32 i = 1; i <= c.parts() * 12; ++i)
            {
                const u32 part = (i - 1) / 12;
                const f32 a = c.sums[static_cast<usize>(part) * SplineCurve::kSteps], b = c.sums[static_cast<usize>(part + 1) * SplineCurve::kSteps];
                Vec2 now{};
                const bool ok = worldToScreen(idx, w.transformPoint(c.at((std::min)(a + (b - a) * static_cast<f32>((i - 1) % 12 + 1) / 12.0f, c.length - 1e-3f)).position), now);
                if (ok && had) if (const f32 d = distToSegment(mouse, was, now); d < closest) { closest = d; index = places[part] + 1; }
                was = now;
                had = ok;
            }
        }
        const bool between = index < children.size() || (!places.empty() && index <= places.back());
        m_brushOverlay.circle(hit.point.toFloat(), { 1, 0, 0 }, { 0, 0, 1 }, 0.25f, between ? rgba(120, 220, 255) : rgba(130, 235, 130), true, 24);
        if (!between && !points.empty()) m_brushOverlay.line(m_scene.transform(points.back()).world.getTranslation(), hit.point.toFloat(), rgba(130, 235, 130, 160), true);
        if (in.mousePressed[0])
        {
            beginEdit("Add Point");
            if (m_snap || in.ctrl) { hit.point.x = toStep(static_cast<f32>(hit.point.x), m_make.moveStep); hit.point.z = toStep(static_cast<f32>(hit.point.z), m_make.moveStep); }
            if (points.empty()) { m_scene.setWorldTransform(spline, m_scene.transform(spline).world.withTranslation(hit.point.toFloat())); m_scene.updateTransforms(); }  // it begins where it is drawn
            (void)addSplinePoint(spline, hit.point, points.empty() ? 0 : index);
            if (m_selected != spline) select(spline);
        }
        return true;
    }

    void EditorApp::drawSplineOverlay()
    {
        const EntityId chosen = m_scene.isValid(m_selected) ? splineAbove(m_scene, m_selected) : ecs::kNullEntity;
        const EditorCamera& cam = m_viewports[m_activeViewport].camera;
        m_scene.registry().each<SplineComponent, TransformComponent>([&](EntityId e, const SplineComponent& s, const TransformComponent& t) {
            const bool sel = e == chosen;
            if (!sel && !m_showIcons) return;
            const SplineCurve c = splineOf(m_scene, e);
            const auto part = [](f32 v) { return static_cast<u8>(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
            const u32 color = rgba(part(s.color.x), part(s.color.y), part(s.color.z), sel ? 255 : 130);
            if (c.parts() > 0)
            {
                const u32 n = std::clamp(static_cast<u32>(c.length / 0.75f), 8u, 600u);
                Vec3 was = t.world.transformPoint(c.at(0.0f).position);
                for (u32 i = 1; i <= n; ++i)
                {
                    const Vec3 now = t.world.transformPoint(c.at((std::min)(c.length * static_cast<f32>(i) / static_cast<f32>(n), c.length - 1e-3f)).position);
                    m_overlay.line(was, now, color, sel);
                    was = now;
                }
            }
            if (!sel) return;
            for (const EntityId p : m_scene.childrenOf(e))
                if (m_scene.registry().has<SplinePointComponent>(p))
                {
                    const Vec3 at = m_scene.transform(p).world.getTranslation();
                    m_overlay.circle(at, cam.right(), cam.up(), (at - cam.position.toFloat()).length() * 0.008f, isSelected(p) ? rgba(255, 255, 255) : color, true, 12);
                }
        });
    }

    void EditorApp::drawSplineSection()
    {
        const EntityId spline = splineAbove(m_scene, m_selected);
        if (!m_scene.isValid(spline) || m_playing) return;
        const SplineCurve c = splineOf(m_scene, spline);
        m_ui.textDim(std::format("Curve: {} points, {:.1f} m", c.knots.size(), c.length));
        if (m_ui.button(m_make.drawing ? "Done Drawing (Enter)##draw" : "Draw Points in the View##draw", { m_ui.availableWidth(), 0 })) m_make.drawing = !m_make.drawing;
        m_ui.tooltip("Click to put points on the surfaces. On the curve itself: a point between two others.");
        const f32 w = (m_ui.availableWidth() - 4.0f) * 0.5f;
        if (m_ui.button("Turn Round##spline", { w, 0 }))
        {
            beginEdit("Turn Round");
            const std::vector<EntityId> children = m_scene.childrenOf(spline);
            for (const EntityId p : children) if (m_scene.registry().has<SplinePointComponent>(p)) m_scene.placeChild(p, 0);
        }
        m_ui.tooltip("The first point becomes the last");
        m_ui.sameLine(4.0f);
        if (m_ui.button("Points to the Ground##spline", { w, 0 }))
        {
            beginEdit("Points to the Ground");
            const EntityId without[] = { spline };
            const SurfaceRays rays(m_scene, without);
            const std::vector<EntityId> children = m_scene.childrenOf(spline);
            for (const EntityId p : children)
                if (SurfaceHit hit; m_scene.registry().has<SplinePointComponent>(p) && rays.cast(m_scene.transform(p).worldPosition + DVec3{ 0, 50, 0 }, { 0, -1, 0 }, 5000.0f, hit))
                    m_scene.setWorldTransform(p, m_scene.transform(p).world.withTranslation(hit.point.toFloat()));
            m_scene.updateTransforms();
        }
        m_ui.spacing();
    }

    // =================================================================================
    // Block-out and curves of the Create menu
    // =================================================================================
    EntityId EditorApp::createBlock(const std::string& name, BlockShape shape, const Vec3& size, EntityId parent, const DVec3& at)
    {
        const EntityId e = m_scene.createEntity(name, parent);
        ecs::Registry& reg = m_scene.registry();
        BlockComponent& b = reg.emplace<BlockComponent>(e);
        b.shape = shape;
        b.size  = size;
        reg.emplace<MeshRendererComponent>(e).material.id = m_assets->resolve("builtin://material/Prototype Grid", reflect::AssetKind::Material);
        ColliderComponent& c = reg.emplace<ColliderComponent>(e);
        c.shape    = ColliderShape::Mesh;
        c.material = "Stone";
        m_scene.transform(e).position = at;
        return e;
    }

    EntityId EditorApp::createOpening(EntityId wall, const std::string& name, const Vec3& at, f32 width, f32 height)
    {
        const EntityId e = m_scene.createEntity(name, wall);
        BlockOpeningComponent& o = m_scene.registry().emplace<BlockOpeningComponent>(e);
        o.width  = width;
        o.height = height;
        m_scene.transform(e).position = DVec3(at);
        return e;
    }

    EntityId EditorApp::createRoom(const std::string& name, const Vec3& size, f32 wall, EntityId parent)  // inner size; the door looks to -z
    {
        const EntityId room = m_scene.createEntity(name, parent);
        editorState(room).group = true;
        const f32 x = size.x * 0.5f, z = size.z * 0.5f, floor = 0.2f;
        (void)createBlock("Floor", BlockShape::Box, { size.x + 2 * wall, floor, size.z + 2 * wall }, room);
        const EntityId front = createBlock("Front Wall", BlockShape::Box, { size.x + 2 * wall, size.y, wall }, room, { 0, floor, -z - wall * 0.5 });
        (void)createOpening(front, "Door", {}, 1.0f, 2.1f);
        (void)createBlock("Back Wall", BlockShape::Box, { size.x + 2 * wall, size.y, wall }, room, { 0, floor, z + wall * 0.5 });
        for (const f32 s : { -1.0f, 1.0f })
        {
            const EntityId side = createBlock(s < 0 ? "Left Wall" : "Right Wall", BlockShape::Box, { wall, size.y, size.z }, room, { s * (x + wall * 0.5f), floor, 0 });
            (void)createOpening(side, "Window", { 0, 0.9f, 0 }, 1.4f, 1.2f);
        }
        return room;
    }

    // A curve with what usually runs along it. The points are in its own space.
    EntityId EditorApp::createCurve(CurveKind kind, EntityId parent, std::span<const Vec3> points)  // none: they are drawn next
    {
        static constexpr const char* kNames[] = { "Spline", "Road", "Path", "Fence", "Wall along a Curve", "Rail" };
        ecs::Registry& reg = m_scene.registry();
        const auto mat = [&](const char* name) { return m_assets->resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };
        const EntityId e = m_scene.createEntity(kNames[static_cast<u32>(kind)], parent);
        reg.emplace<SplineComponent>(e);
        for (const Vec3& p : points)
        {
            const EntityId k = m_scene.createEntity(std::format("Point {}", m_scene.childrenOf(e).size() + 1), e);
            reg.emplace<SplinePointComponent>(k);
            m_scene.transform(k).position = DVec3(p);
        }
        const auto along = [&](const char* name, SplineFill fill, const char* material) -> SplineMeshComponent& {
            const EntityId m = m_scene.createEntity(name, e);
            reg.emplace<MeshRendererComponent>(m).material.id = mat(material);
            SplineMeshComponent& s = reg.emplace<SplineMeshComponent>(m);
            s.fill = fill;
            if (fill != SplineFill::Ribbon) s.mesh.id = m_assets->cube;
            return s; };
        const auto solid = [&] { ColliderComponent& c = reg.emplace<ColliderComponent>(m_scene.childrenOf(e).back()); c.shape = ColliderShape::Mesh; c.material = "Stone"; };
        switch (kind)
        {
        case CurveKind::Empty: break;
        case CurveKind::Road: { SplineMeshComponent& s = along("Surface", SplineFill::Ribbon, "Rough Stone"); s.width = 5.0f; s.offset.y = 0.05f; break; }
        case CurveKind::Path: { SplineMeshComponent& s = along("Surface", SplineFill::Ribbon, "Rough Stone"); s.width = 1.4f; s.offset.y = 0.03f; s.detail = 0.3f; break; }
        case CurveKind::Fence:
        {
            SplineMeshComponent& posts = along("Posts", SplineFill::Copies, "Wood");
            posts.scale = { 0.11f, 1.2f, 0.11f}; posts.spacing = 2.0f; posts.offset = { 0, 0.55f, 0 };
            for (const f32 y : { 0.45f, 0.92f })
            {
                SplineMeshComponent& rail = along(y < 0.5f ? "Lower Rail" : "Upper Rail", SplineFill::Bend, "Wood");
                rail.scale = { 0.045f, 0.12f, 1.0f }; rail.spacing = 2.0f; rail.offset = { 0, y, 0 };
            }
            solid();
            break;
        }
        case CurveKind::Wall: { SplineMeshComponent& s = along("Stones", SplineFill::Bend, "Rough Stone"); s.scale = { 0.35f, 2.4f, 1.0f }; s.spacing = 1.0f; s.offset = { 0, 1.1f, 0 }; solid(); break; }
        case CurveKind::Rail: { SplineMeshComponent& s = along("Rail", SplineFill::Bend, "Copper"); s.scale = { 0.06f, 0.06f, 1.0f }; s.spacing = 0.5f; s.offset = { 0, 1.0f, 0 }; s.onGround = false; break; }
        }
        return e;
    }

    void EditorApp::drawBuildMenus(EntityId parent)
    {
        const bool child = m_scene.isValid(parent);
        const auto done = [&](EntityId e) { if (!child) placeNew(e); m_scene.updateTransforms(); select(e); };
        if (m_ui.beginSubMenu("Block-Out"))
        {
            struct Item { const char* name; BlockShape shape; Vec3 size; };
            static constexpr Item kItems[] = { { "Box", BlockShape::Box, { 2, 2, 2 } }, { "Wall", BlockShape::Box, { 4, 3, 0.2f } }, { "Wall with Door", BlockShape::Box, { 4, 3, 0.2f } },
                { "Wall with Window", BlockShape::Box, { 4, 3, 0.2f } }, { "Floor", BlockShape::Box, { 4, 0.2f, 4 } }, { "Stairs", BlockShape::Stairs, { 1.4f, 3, 4.6f } },
                { "Ramp", BlockShape::Ramp, { 2, 1.5f, 5 } }, { "Gable Roof", BlockShape::Roof, { 6, 2, 5 } }, { "Column", BlockShape::Column, { 0.5f, 3, 0.5f } } };
            for (const Item& it : kItems)
                if (m_ui.menuItem(it.name))
                {
                    beginEdit("Create Block");
                    const EntityId e = createBlock(it.name, it.shape, it.size, parent);
                    if (std::string_view(it.name).ends_with("Door")) (void)createOpening(e, "Door", {}, 1.0f, 2.1f);
                    if (std::string_view(it.name).ends_with("Window")) (void)createOpening(e, "Window", { 0, 0.9f, 0 }, 1.4f, 1.2f);
                    done(e);
                }
            if (m_ui.menuItem("Room")) { beginEdit("Create Room"); done(createRoom("Room", { 5, 2.8f, 4 }, 0.25f, parent)); }
            m_ui.separator();
            const bool onBlock = m_scene.isValid(m_selected) && m_scene.registry().has<BlockComponent>(m_selected);
            if (m_ui.menuItem("Opening in the Selected Block", {}, false, onBlock)) { beginEdit("Create Opening"); const EntityId wall = m_selected; select(createOpening(wall, "Opening", {}, 1.0f, 2.1f)); m_scene.updateTransforms(); }
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("Splines"))
        {
            static constexpr std::pair<const char*, CurveKind> kKinds[] = { { "Road", CurveKind::Road }, { "Path", CurveKind::Path }, { "Fence", CurveKind::Fence }, { "Wall along a Curve", CurveKind::Wall }, { "Rail", CurveKind::Rail }, { "Empty Spline", CurveKind::Empty } };
            for (const auto& [name, kind] : kKinds)
                if (m_ui.menuItem(name))
                {
                    beginEdit("Create Spline");
                    select(createCurve(kind, parent));
                    m_scene.updateTransforms();
                    m_make.drawing = true;
                    notify("Click to draw points, Enter when done");
                }
            m_ui.endSubMenu();
        }
    }

    void EditorApp::drawSnapMenu()
    {
        if (m_ui.button("v##snapMenu", { m_ui.frameHeight(), 0 })) m_ui.openPopup("##snap");
        m_ui.tooltip("How things snap");
        if (!m_ui.beginPopup("##snap", 250.0f * m_ui.style().scale)) return;
        (void)m_ui.dragFloat("Move (m)", m_make.moveStep, 0.01f, 0.001f, 1000.0f, "{:.2f}");
        (void)m_ui.dragFloat("Turn (deg)", m_make.turnStep, 0.5f, 0.1f, 180.0f, "{:.1f}");
        (void)m_ui.dragFloat("Scale", m_make.scaleStep, 0.01f, 0.001f, 10.0f, "{:.2f}");
        (void)m_ui.checkbox("On the World Grid", m_make.toGrid);
        m_ui.tooltip("Places are multiples of the step. Off: steps from where it was.");
        (void)m_ui.checkbox("To Other Things", m_make.toThings);
        m_ui.tooltip("Sides meet those of the neighbours when they come close, also with Snap off.");
        (void)m_ui.checkbox("Turn to the Surface", m_make.turnToSurface);
        m_ui.tooltip("When the middle of the gizmo is dragged over surfaces");
        m_ui.endPopup();
    }

    // =================================================================================
    // Plants: the Build tab and its brush
    // =================================================================================
    namespace
    {
        struct PlantKind { const char *name, *mesh, *material; f32 spacing, low, high, slope, trunk, tall, wind; bool lean, far_; f32 seen; };
        constexpr PlantKind kPlants[] = {
            { "Grass", "grass_clump", "Grass Foliage", 0.55f, 0.7f, 1.3f, 50, 0, 1, 0.8f, true, false, 90 },
            { "Fern", "fern", "Birch Tree", 1.3f, 0.7f, 1.3f, 45, 0, 1, 0.4f, true, false, 120 },
            { "Shrub", "shrub", "Oak Tree", 2.2f, 0.7f, 1.3f, 40, 0, 1, 0.3f, false, false, 200 },
            { "Boulder", "boulder", "Mossy Rock", 5.0f, 0.4f, 1.8f, 60, 0, 1, 0.0f, true, false, 400 },
            { "Oak", "tree_oak", "Oak Tree", 9.0f, 0.8f, 1.15f, 32, 0.32f, 5, 0.3f, false, true, 2000 },
            { "Birch", "tree_birch", "Birch Tree", 5.0f, 0.8f, 1.2f, 35, 0.17f, 6, 0.35f, false, true, 2000 },
            { "Fir", "tree_fir", "Fir Tree", 5.5f, 0.8f, 1.2f, 40, 0.25f, 8, 0.25f, false, true, 2000 },
            { "Young Fir", "tree_fir_young", "Fir Tree", 3.0f, 0.7f, 1.3f, 40, 0.13f, 4, 0.25f, false, true, 2000 } };
    }

    EntityId EditorApp::createPlant(const std::string& kind)
    {
        EntityId home = m_scene.findByName("Plants");
        if (!m_scene.isValid(home) || m_scene.isValid(m_scene.parentOf(home))) home = m_scene.createEntity("Plants");
        const EntityId e = m_scene.createEntity(kind, home);
        FoliageComponent& f = m_scene.registry().emplace<FoliageComponent>(e);
        f.painted = true;
        for (const PlantKind& k : kPlants)
        {
            if (kind != k.name) continue;
            f.mesh.id     = content::AssetDatabase::idFromPath(std::string("builtin://mesh/") + k.mesh);
            f.material.id = content::AssetDatabase::idFromPath(std::string("builtin://material/") + k.material);
            if (!m_assets->mesh(f.mesh.id)) (void)loadBuiltinTree(*m_assets, f.mesh.id);
            if (!m_assets->material(f.material.id)) (void)loadBuiltinTree(*m_assets, f.material.id);
            f.spacing = k.spacing; f.minScale = k.low; f.maxScale = k.high; f.maxSlopeDegrees = k.slope; f.trunkRadius = k.trunk; f.trunkHeight = k.tall;
            f.windStrength = k.wind; f.alignToNormal = k.lean; f.impostor = k.far_; f.cullDistance = k.seen;
        }
        m_scene.updateTransforms();
        updateSceneFoliage(m_scene);
        return e;
    }

    void EditorApp::drawBuildPanel()
    {
        const ui::Style& st = m_ui.style();
        m_ui.heading("Plants and Props");
        ecs::Registry& reg = m_scene.registry();
        std::vector<EntityId> plants;
        reg.each<FoliageComponent>([&](EntityId e, const FoliageComponent& f) { if (f.painted) plants.push_back(e); });
        std::erase_if(m_make.brushOn, [&](u64 id) { return std::ranges::none_of(plants, [&](EntityId e) { return m_scene.uuid(e) == id; }); });
        for (const EntityId e : plants)
        {
            m_ui.pushId(m_scene.uuid(e));
            const u64 id = m_scene.uuid(e);
            bool on = std::ranges::find(m_make.brushOn, id) != m_make.brushOn.end();
            if (m_ui.checkbox(std::format("{} ({})##on", m_scene.name(e), reg.get<FoliageComponent>(e).instanceWorlds.size()), on))
            {
                if (on) m_make.brushOn.push_back(id); else std::erase(m_make.brushOn, id);
                if (on) select(e);
            }
            m_ui.popId();
        }
        if (plants.empty()) m_ui.textWrapped("Nothing to paint with yet. Add plants, or a mesh from the scene.", st.textDim);
        if (m_ui.button("Add Plant##plants", { m_ui.availableWidth(), 0 })) m_ui.openPopup("##addPlant");
        if (m_ui.beginPopup("##addPlant"))
        {
            const auto added = [&](EntityId e) { m_make.brushOn.push_back(m_scene.uuid(e)); select(e); };
            for (const PlantKind& k : kPlants) if (m_ui.menuItem(k.name)) { beginEdit("Add Plant"); added(createPlant(k.name)); }
            m_ui.separator();
            const auto* mr = m_scene.isValid(m_selected) ? reg.tryGet<MeshRendererComponent>(m_selected) : nullptr;
            if (m_ui.menuItem("The Selected Mesh", {}, false, mr && mr->mesh.isValid() && !reg.has<SkinnedMeshComponent>(m_selected)))
            {
                beginEdit("Add Plant");
                const reflect::AssetRef mesh = mr->mesh, material = mr->material;
                const std::string name = m_scene.name(m_selected);
                const EntityId e = createPlant(name);
                FoliageComponent& f = reg.get<FoliageComponent>(e);
                f.mesh = mesh; f.material = material; f.windStrength = 0.0f; f.cullDistance = 500.0f;
                if (const content::MeshAsset* m = m_assets->mesh(mesh.id)) f.spacing = (std::max)((m->bounds.max.x - m->bounds.min.x), 0.2f) * 1.5f;
                added(e);
            }
            m_ui.endPopup();
        }
        m_ui.spacing();
        if (m_ui.button(m_make.painting ? "Stop Painting (Esc)##paint" : "Paint in the View##paint", { m_ui.availableWidth(), 0 })) m_make.painting = !m_make.painting;
        m_ui.tooltip("Drag over the ground. Shift takes away. Kinds with a tick are painted.");
        (void)m_ui.dragFloat("Brush Radius (m)", m_make.radius, 0.05f, 0.2f, 200.0f, "{:.1f}");
        (void)m_ui.sliderFloat("Amount", m_make.amount, 0.02f, 1.0f, 2);
        m_ui.tooltip("How fast the ground fills up. The spacing of each kind says how full.");
        if (m_make.painting && m_make.brushOn.empty()) m_ui.text("Tick a kind to paint with it", rgba(255, 180, 90));

        const EntityId e = m_selected;
        if (auto* f = m_scene.isValid(e) ? reg.tryGet<FoliageComponent>(e) : nullptr; f && f->painted)
        {
            m_ui.spacing();
            m_ui.heading(m_scene.name(e));
            bool changed = m_ui.dragFloat("Spacing (m)", f->spacing, 0.01f, 0.05f, 200.0f, "{:.2f}");
            changed |= m_ui.dragFloat("Smallest Size", f->minScale, 0.01f, 0.05f, 20.0f, "{:.2f}");
            changed |= m_ui.dragFloat("Largest Size", f->maxScale, 0.01f, 0.05f, 20.0f, "{:.2f}");
            changed |= m_ui.dragFloat("Steepest Ground (deg)", f->maxSlopeDegrees, 0.5f, 0.0f, 180.0f, "{:.0f}");
            changed |= m_ui.checkbox("Leans with the Ground", f->alignToNormal);
            changed |= m_ui.dragFloat("Trunk Radius (m)", f->trunkRadius, 0.01f, 0.0f, 10.0f, "{:.2f}");
            m_ui.tooltip("More than 0: characters do not walk through them");
            if (changed) beginEdit("Edit Plant");
            if (m_ui.button("Take Away All of It##plants", { m_ui.availableWidth(), 0 }) && !f->instanceWorlds.empty())
            {
                beginEdit("Clear Plants");
                f->instanceWorlds.clear();
                ++f->revision;
                storePlants(*f);
            }
        }
        m_ui.spacing();
        m_ui.heading("In the Viewport");
        m_ui.textWrapped("Ctrl+click: select more. Drag a frame around things. Ctrl+G: group, Ctrl+Shift+G: ungroup. H: hide. End: drop to the floor. Drag the middle of the move gizmo over surfaces.", st.textDim);
    }

    bool EditorApp::paintPlantsInView(u32 idx, bool hovered)  // true: the mouse is the brush's
    {
        const platform::InputState& in = m_window->input();
        const auto finish = [&] {
            if (!m_make.stroke) return;
            m_make.stroke = false;
            for (const u64 id : m_make.brushOn)
                if (const EntityId e = m_scene.findByUuid(id); m_scene.isValid(e)) if (auto* f = m_scene.registry().tryGet<FoliageComponent>(e)) storePlants(*f);
            m_scene.touch(); };
        if (m_make.painting && !m_ui.wantsKeyboard() && in.pressed(VK_ESCAPE)) m_make.painting = false;
        if (!m_make.painting || m_rightTab != kBuildTab || m_playing) { finish(); return false; }
        if (!in.mouseDown[0]) finish();
        Vec3 from{}, way{};
        SurfaceHit hit;
        if (!hovered || m_flying || !screenRay(idx, in.mouseX, in.mouseY, from, way) || !surfaces().cast(DVec3(from), way, 5000.0f, hit)) return hovered || m_make.stroke;
        const Vec3 side = Vec3::cross(hit.normal, std::abs(hit.normal.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized();
        m_brushOverlay.circle(hit.point.toFloat() + hit.normal * 0.03f, side, Vec3::cross(hit.normal, side), m_make.radius, in.shift ? rgba(255, 110, 90) : rgba(130, 235, 130), true, 64);
        if (in.mousePressed[0] && !in.alt && !m_make.brushOn.empty())
        {
            beginEdit(in.shift ? "Erase Plants" : "Paint Plants");
            m_make.stroke = true;
            m_make.owed   = 0.0f;
        }
        if (!m_make.stroke) return true;
        m_make.owed += m_dt;
        for (const u64 id : m_make.brushOn)
        {
            const EntityId e = m_scene.findByUuid(id);
            auto* f = m_scene.isValid(e) ? m_scene.registry().tryGet<FoliageComponent>(e) : nullptr;
            if (!f) continue;
            PlantBrush b{ hit.point, hit.normal, m_make.radius, (std::max)(f->spacing, 0.05f), 0, in.shift };
            const f32 room = b.radius * b.radius / (b.spacing * b.spacing) * 4.0f + 1.0f;  // about as many as fit
            b.tries = static_cast<u32>(std::clamp(room * m_make.amount * m_make.owed * 8.0f + chanceOf(m_make.chance), 0.0f, 400.0f));
            (void)paintPlants(*f, &surfaces(), b, m_make.chance);
        }
        m_make.owed = 0.0f;
        return true;
    }

    // =================================================================================
    // Self-test: on a floor of its own beside whatever scene is open; everything is undone at the end.
    // =================================================================================
    std::string EditorApp::checkBuildTools()
    {
        const usize was = m_scene.entityCount(), undoWas = m_undo.size();
        const u64 selectedWas = m_scene.isValid(m_selected) ? m_scene.uuid(m_selected) : 0;
        const auto commit = [&] { m_transactionOpen = false; m_clean = takeSnapshot(""); };
        const auto named = [&](const char* n) { return m_scene.findByName(n); };
        const auto run = [&]() -> std::string {
            beginEdit("Check");
            (void)createBlock("T253 Floor", BlockShape::Box, { 60, 1, 40 }, ecs::kNullEntity, { 5020, -1, 0 });
            EntityId a = createBlock("T253 A", BlockShape::Box, { 2, 2, 2 }, ecs::kNullEntity, { 5000, 0, 0 }), b = createBlock("T253 B", BlockShape::Box, { 2, 2, 2 }, ecs::kNullEntity, { 5010, 5, 0.25 });
            m_scene.updateTransforms();
            m_build.update(m_scene, *m_assets, true);
            commit();

            const EntityId both[] = { a, b };
            selectAll(both);
            if (selection().size() != 2 || m_selected != b || !isSelected(a)) return "two things selected";
            selectMore(a);
            if (selection().size() != 1 || isSelected(a)) return "one of two taken out of the selection";
            selectMore(a);
            if (selection().size() != 2 || m_selected != a) return "one more selected";

            groupSelection();
            const EntityId g = m_selected;
            if (g == a || m_scene.parentOf(a) != g || m_scene.parentOf(b) != g || (m_scene.transform(b).worldPosition - DVec3{ 5010, 5, 0.25 }).length() > 2e-3) return "a group";
            if (pickable(a) != a) return "a click in the selected group";
            select(ecs::kNullEntity);
            if (pickable(a) != g) return "a click on a group";
            editorState(g).locked = true;
            if (m_scene.isValid(pickable(b))) return "a click on something locked";
            editorState(g).locked = false;
            select(g);
            hideSelection();
            applyEditorState();
            if (!m_scene.registry().get<MeshRendererComponent>(a).hiddenHere) return "a hidden group";
            hideSelection();
            applyEditorState();
            if (m_scene.registry().get<MeshRendererComponent>(a).hiddenHere) return "a group that is shown again";
            commit();
            ungroupSelection();
            if (m_scene.isValid(g) || selection().size() != 2 || m_scene.isValid(m_scene.parentOf(a))) return "a group taken apart";
            commit();
            undo();  // the group is back
            a = named("T253 A");
            if (!m_scene.isValid(a) || !m_scene.isValid(m_scene.parentOf(a))) return "undo of ungrouping";
            redo();
            a = named("T253 A");
            b = named("T253 B");
            if (m_scene.isValid(m_scene.parentOf(a))) return "redo of ungrouping";

            m_build.update(m_scene, *m_assets, true);
            m_scene.updateTransforms();
            select(b);
            dropSelection();
            if (const f64 y = m_scene.transform(b).worldPosition.y; std::abs(y) > 2e-3) return std::format("dropped to {:.4f}", y);
            commit();

            const GizmoMode mode = m_gizmoMode;
            const bool things = m_make.toThings;
            m_gizmoMode     = GizmoMode::Translate;
            m_make.toThings = true;
            beginMove();
            const f32 near_ = snapToThings({ 1, 0, 0 }, -7.9f, 0.3f), away = snapToThings({ 1, 0, 0 }, -7.0f, 0.3f);
            m_dragStartWorld = m_scene.transform(b).world;
            m_make.toThings = things;
            m_gizmoMode     = mode;
            if (std::abs(near_ + 8.0f) > 2e-3f || std::abs(away + 7.0f) > 1e-4f) return std::format("snapping to a neighbour: {:.3f}, {:.3f}", near_, away);
            m_make.dragRays = std::make_unique<SurfaceRays>(m_scene, std::span<const EntityId>(&b, 1));
            if (!moveOverSurface({ 5000.5f, 30.0f, 0.5f }, { 0, -1, 0 }, false) || (m_scene.transform(b).position - DVec3{ 5000.5, 2.0, 0.5 }).length() > 2e-3) return "a thing dragged on top of another";
            m_make.dragRays.reset();
            m_scene.updateTransforms();

            const EntityId two[] = { a, b };
            selectAll(two);
            const usize before = m_scene.entityCount();
            duplicateSelection();
            if (m_scene.entityCount() != before + 2 || selection().size() != 2 || isSelected(a)) return "two things duplicated";
            deleteSelection();
            if (m_scene.entityCount() != before || !selection().empty()) return "two things deleted";
            commit();

            static constexpr Vec3 kWay[] = { { 5000, 0, 10 }, { 5010, 0, 10 }, { 5030, 0, 10 } };
            const EntityId road = createCurve(CurveKind::Road, ecs::kNullEntity, kWay);
            m_scene.updateTransforms();
            select(addSplinePoint(road, { 5020, 0, 14 }, 2));
            duplicateSelection();
            m_scene.transform(m_selected).position.x += 4.0;
            m_scene.updateTransforms();
            const SplineCurve c = splineOf(m_scene, road);
            if (c.knots.size() != 5 || std::abs(c.knots[2].place.x - 5020.0f) > 1e-2f || std::abs(c.knots[3].place.x - 5024.0f) > 1e-2f) return "points between others";
            m_build.update(m_scene, *m_assets, true);
            const auto* surface = m_assets->mesh(m_scene.registry().get<MeshRendererComponent>(m_scene.childrenOf(road)[5]).mesh.id);
            if (!surface) return "a road has no surface";
            if (surface->bounds.max.y - surface->bounds.min.y > 0.13f || surface->bounds.max.x - surface->bounds.min.x < 29.5f) return std::format("the surface of a road: {:.3f} to {:.3f} m high, {:.2f} to {:.2f}", surface->bounds.min.y, surface->bounds.max.y, surface->bounds.min.x, surface->bounds.max.x);

            const EntityId grass = createPlant("Grass");
            m_scene.name(grass) = "T253 Grass";
            u32 chance = 5;
            const SurfaceRays rays(m_scene);
            FoliageComponent& f = m_scene.registry().get<FoliageComponent>(grass);
            const u32 grown = paintPlants(f, &rays, { { 5030, 0, -8 }, { 0, 1, 0 }, 4.0f, 0.5f, 300, false }, chance);
            storePlants(f);
            commit();
            beginEdit("Check");
            m_scene.registry().get<FoliageComponent>(grass).instanceWorlds.clear();
            storePlants(m_scene.registry().get<FoliageComponent>(grass));
            commit();
            undo();
            updateSceneFoliage(m_scene);
            const EntityId back = named("T253 Grass");
            if (grown < 40 || !m_scene.isValid(back) || m_scene.registry().get<FoliageComponent>(back).instanceWorlds.size() != grown) return std::format("{} plants, undone", grown);
            return {};
        };
        commit();
        const std::string fault = run();
        commit();
        while (m_undo.size() > undoWas) undo();
        m_redo.clear();
        select(m_scene.findByUuid(selectedWas));
        m_make.rays.reset();
        if (fault.empty() && m_scene.entityCount() != was) return std::format("{} entities in place of {} after undoing everything", m_scene.entityCount(), was);
        return fault;
    }
}
