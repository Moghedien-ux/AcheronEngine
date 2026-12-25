// The "Effect" tab (T25.5): particle effects made of layers, layers made of blocks. What is changed is seen at once on every entity
// of the scene that plays the effect. Docs/Gameplay/Phase25.md, section T25.5.
#include "EditorApp.h"
#include "GraphCanvas.h"
#include <Acheron/VFX/Effect.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace acheron::editor
{
    using ui::Rect;
    using ui::rgba;
    using namespace vfx;

    namespace
    {
        constexpr const char* kFolder = "Content/Effects/";
        constexpr const char* kStages[] = { "Spawn", "Start", "Move", "Look", "Events" };
        constexpr const char* kStageTips[] = { "How many appear, and when", "Where they appear, how fast, how big and for how long", "What moves them in every frame", "How they are drawn", "Particles that make particles of another layer" };
        constexpr const char* kSamples[] = { "Fire", "Smoke", "Sparks", "MagicHit" };

        u32 shown(const Vec4& c)
        {
            const f32 most = (std::max)({ c.x, c.y, c.z, 1.0f });  // bright ones keep their hue
            const auto part = [&](f32 v) { return static_cast<u32>(std::pow(std::clamp(v / most, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f + 0.5f); };
            return rgba(part(c.x), part(c.y), part(c.z));
        }
        Vec4 same(f32 v) { return { v, v, v, v }; }
        std::vector<std::string> split(std::string_view s)
        {
            std::vector<std::string> out;
            for (usize from = 0; from <= s.size();)
            {
                const usize to = (std::min)(s.find('|', from), s.size());
                out.emplace_back(s.substr(from, to - from));
                from = to + 1;
            }
            return out;
        }
    }

    struct EditorApp::EffectEdit
    {
        struct File
        {
            Effect doc;
            std::string text, saved, error;
            std::vector<std::string> undo, redo;
            bool kept{ false };
            i32 layer{ 0 };
        };
        std::map<u64, File> files;
        u64 open{ 0 };
        bool hasKeys{ false }, repeat{ true };
        u32 curve{ 0 };      // whose key is chosen
        i32 key{ -1 };
        bool dragKey{ false };
        f32 mouseX{ 0.0f }, mouseY{ 0.0f };  // when it was dragged last
        std::map<u64, std::string> problems;  // of shaders, by their hash
        [[nodiscard]] File* now() { const auto it = files.find(open); return it == files.end() ? nullptr : &it->second; }
    };

    bool EditorApp::effectHasKeys() const { return m_bottomTab == kEffectTab && m_effectEdit && m_effectEdit->hasKeys; }

    void EditorApp::openEffect(u64 id)
    {
        const content::EffectAsset* a = m_assets->effect(id);
        if (!a) return;
        if (!m_effectEdit) m_effectEdit = std::make_shared<EffectEdit>();
        m_bottomTab = kEffectTab;
        m_effectEdit->open = id;
        m_effectEdit->key = -1;
        if (m_effectEdit->files.contains(id)) return;
        EffectEdit::File& f = m_effectEdit->files[id];
        if (a->effect) f.doc = *a->effect;
        else (void)readEffect(a->json, f.error);
        f.text = f.saved = writeEffect(f.doc);
    }

    void EditorApp::createEffect(const std::string& sample)
    {
        const std::filesystem::path folder = std::filesystem::path(m_assets->contentRoot()) / kFolder;
        std::error_code ec;
        std::string name = sample.empty() ? "Effect" : sample;
        for (u32 i = 1; std::filesystem::exists(folder / (name + std::string(kEffectExtension)), ec); ++i) name = std::format("{}{}", sample.empty() ? "Effect" : sample, i + 1);
        const std::string path = kFolder + name + std::string(kEffectExtension);
        std::filesystem::create_directories(folder, ec);
        if (!graphWriteFileAtomic((folder / (name + std::string(kEffectExtension))).string(), writeEffect(sampleEffect(sample)))) { notify(std::format("Cannot write {}", path)); return; }
        if (const u64 id = loadEffectFile(*m_assets, path)) openEffect(id);
    }

    void EditorApp::saveEffects()
    {
        if (!m_effectEdit) return;
        for (auto& [id, f] : m_effectEdit->files)
        {
            if (f.text == f.saved || !f.error.empty()) continue;
            const std::string path = m_assets->pathOf(id);
            if (!graphWriteFileAtomic((std::filesystem::path(m_assets->contentRoot()) / path).string(), f.text)) { notify(std::format("Cannot write {}", path)); continue; }
            f.saved = f.text;
            notify(std::format("Saved {}", path));
        }
    }

    ecs::EntityId EditorApp::placeEffect(u64 id, const DVec3& at)
    {
        beginEdit("Place Effect");
        const ecs::EntityId e = m_scene.createEntity(m_assets->nameOf(id));
        m_scene.transform(e).position = at;
        m_scene.registry().emplace<world::EffectComponent>(e).effect.id = id;
        m_scene.updateTransforms();
        select(e);
        return e;
    }

    // The four samples, each `count` times, without files. By hand: the same with GPU Particle Emitters, to compare what they cost.
    void EditorApp::createEffectsDemoScene(u32 count, bool byHand)
    {
        using namespace world;
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        ecs::Registry& reg = m_scene.registry();
        reg.emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const ecs::EntityId sun = createLight(LightType::Directional);
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 12.0f, -50.0f, 0.0f });
        const ecs::EntityId floor = createPrimitive("Floor", m_assets->cube, 0, ecs::kNullEntity);
        m_scene.transform(floor).position = { 0, -0.5, 0 };
        m_scene.transform(floor).scale = { 60.0f, 1.0f, 60.0f };
        reg.emplace<ColliderComponent>(floor);
        for (u32 i = 0; i < 4; ++i)
        {
            Effect fx = sampleEffect(kSamples[i]);
            if (!fx.loops) { fx.loops = true; fx.duration = 1.4f; }
            const std::string path = std::format("demo://{}", kSamples[i]);
            const u64 id = m_assets->addEffect(path, {});
            std::string error;
            if (!updateEffectAsset(*m_assets, id, writeEffect(fx), error)) ACH_LOG_WARN("Effects", "{}", error);
            for (u32 n = 0; n < count; ++n)
            {
                const DVec3 at{ -4.5 + 3.0 * i, i >= 2 ? 0.9 : 0.0, 3.0 * n };
                const ecs::EntityId e = m_scene.createEntity(kSamples[i]);
                m_scene.transform(e).position = at;
                if (!byHand) { reg.emplace<EffectComponent>(e).effect.id = id; continue; }
                const ParameterOf usual = [&](const std::string& name) { const Parameter* p = fx.parameter(name); return p ? p->value : same(1); };
                for (const Layer& l : fx.layers)
                {
                    const ecs::EntityId part = m_scene.createEntity(std::format("{}{} {}", kSamples[i], n, l.name), e);
                    i32 next = -1;
                    ParticleEmitterComponent p = lowerLayer(fx, l, m_assets.get(), next);
                    if (next >= 0) p.eventTargetEntity = std::format("{}{} {}", kSamples[i], n, fx.layers[static_cast<usize>(next)].name);
                    const auto of = [&](const char* block, const char* field, f32 t, f32 otherwise) {
                        const Block* b = l.find(block);
                        if (!b) return Vec4(otherwise);
                        const Value& v = (*b)[field];
                        const Vec4 k = v.kind == ValueKind::Parameter ? usual(v.text) : same(1);
                        const Vec4 x = v.kind == ValueKind::Curve ? v.at(t) : v.kind == ValueKind::Random ? (t < 0.5f ? v.a : v.b) : v.a;
                        return Vec4(x.x * k.x, x.y * k.y, x.z * k.z, 1.0f); };
                    p.emissionRate = of("rate", "perSecond", 0, 0).x + of("burst", "count", 0, 0).x / fx.duration;
                    p.lifetimeMin = of("life", "seconds", 0, 1).x; p.lifetimeMax = of("life", "seconds", 1, 1).x;
                    p.speedMin = of("cone", "speed", 0, 0).x + of("outward", "speed", 0, 0).x; p.speedMax = of("cone", "speed", 1, 0).x + of("outward", "speed", 1, 0).x;
                    p.spreadDegrees = l.find("outward") ? 180.0f : of("cone", "angle", 0, 0).x;
                    p.gravity = of("gravity", "pull", 0, 0).xyz() + of("force", "push", 0, 0).xyz();
                    p.drag = of("drag", "amount", 0, 0).x;
                    p.curlNoiseStrength = of("noise", "strength", 0, 0).x; p.curlFrequency = of("noise", "detail", 0, 0).x;
                    const f32 size = 0.5f * (of("size", "metres", 0, 0.1f).x + of("size", "metres", 1, 0.1f).x);
                    p.sizeStart = size * of("grow", "times", 0, 1).x; p.sizeEnd = size * of("grow", "times", 1, 1).x;
                    p.colorStart = of("colour", "is", 0, 1).xyz(); p.colorEnd = of("colour", "is", 1, 1).xyz();
                    p.emissiveIntensity = of("brightness", "is", 0.5f, 1).x;
                    p.opacity = std::clamp(of("opacity", "is", 0.4f, 1).x, 0.0f, 1.0f);
                    p.shapeRadius = (std::max)(of("disc", "radius", 0, 0.01f).x, of("sphere", "radius", 0, 0.01f).x);
                    p.vortexStrength = of("vortex", "swirl", 0, 0).x; p.vortexPull = of("vortex", "pull", 0, 0).x;
                    p.prewarmSeconds = fx.prewarm;
                    reg.emplace<ParticleEmitterComponent>(part) = p;
                }
            }
        }
        EditorCamera& c = m_viewports[0].camera;
        c.position = { 0, 1.8, -7.5 };
        c.yaw = 0.0f;
        c.pitch = -0.04f;
        m_scene.updateTransforms();
    }

    // The effect of an entity: its parameters, as this one has them.
    void EditorApp::drawEffectSection(world::EffectComponent& c)
    {
        const content::EffectAsset* a = m_assets->effect(c.effect.id);
        if (!a || !a->effect) return;
        const auto own = readEffectValues(c.values);
        for (const Parameter& p : a->effect->parameters)
        {
            const auto it = std::ranges::find_if(own, [&](const auto& v) { return v.first == p.name; });
            Vec4 v = it != own.end() ? it->second : p.value;
            bool changed = false;
            if (p.type == FieldType::Number) { changed = m_ui.dragFloat(p.name, v.x, 0.01f); v = same(v.x); }
            else
            {
                Vec3 x = v.xyz();
                changed = p.type == FieldType::Color ? m_ui.colorEdit(p.name, x) : m_ui.dragFloat3(p.name, x, 0.01f);
                v = Vec4(x, 1.0f);
            }
            if (changed) { beginEdit("Effect Value"); setEffectValue(c, p.name, v); }
        }
        const f32 half = (m_ui.availableWidth() - 6) * 0.5f;
        if (m_ui.button("Edit Effect", { half, 0 })) openEffect(c.effect.id);
        m_ui.sameLine(6);
        if (m_ui.button("Play Again", { half, 0 })) { c.restart = true; c.playing = true; }
    }

    void EditorApp::drawEffectPanel(const Rect&)
    {
        if (!m_effectEdit) m_effectEdit = std::make_shared<EffectEdit>();
        EffectEdit& e = *m_effectEdit;
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale, gap = 6.0f * s;
        const Rect all = m_ui.contentRegion();
        const platform::InputState& in = m_window->input();
        if (in.mousePressed[0] || in.mousePressed[1]) e.hasKeys = m_ui.isHovering(all);

        // ---- the effects of the project ----
        const f32 listW = 170.0f * s;
        m_ui.beginPanel("##effects", { all.x, all.y, listW, all.h }, true, rgba(24, 25, 29));
        for (const u64 id : std::vector<u64>(m_assets->effects()))
        {
            const std::string path = m_assets->pathOf(id);
            if (path.contains("://")) continue;
            const auto f = e.files.find(id);
            if (m_ui.selectable(m_assets->nameOf(id) + (f != e.files.end() && f->second.text != f->second.saved ? " *" : "") + "##" + path, e.open == id)) openEffect(id);
            m_ui.tooltip(path);
        }
        if (m_ui.button("New Effect", { m_ui.availableWidth(), 0 })) m_ui.openPopup("##newEffect");
        if (m_ui.beginPopup("##newEffect", 170.0f * s))
        {
            if (m_ui.menuItem("Empty")) createEffect({});
            for (const char* n : kSamples) if (m_ui.menuItem(std::format("Like {}", n))) createEffect(n);
            m_ui.endPopup();
        }
        m_ui.endPanel();

        EffectEdit::File* file = e.now();
        const Rect rest{ all.x + listW + gap, all.y, all.w - listW - gap, all.h };
        if (!file)
        {
            m_ui.beginPanel("##noEffect", rest, false, 0);
            m_ui.textWrapped("An effect has layers of particles. A layer is made of blocks: how many appear, where, what moves them, how they look and what happens when they end. Every layer becomes one compute shader.", st.textDim);
            m_ui.endPanel();
            return;
        }
        EffectEdit::File& f = *file;
        const content::EffectAsset* asset = m_assets->effect(e.open);
        bool changed = false;
        if (!in.mouseDown[0] && !m_ui.anyItemActive()) { f.kept = false; e.dragKey = false; }
        const auto step = [&](bool forward) {
            auto& from = forward ? f.redo : f.undo;
            if (from.empty()) return;
            (forward ? f.undo : f.redo).push_back(f.text);
            std::string error;
            if (auto d = readEffect(from.back(), error)) f.doc = std::move(*d);
            f.text = from.back();
            from.pop_back();
            e.key = -1;
            (void)updateEffectAsset(*m_assets, e.open, f.text, error);
        };

        // ---- the effect: layers and parameters ----
        std::vector<ecs::EntityId> players;
        m_scene.registry().each<world::EffectComponent>([&](ecs::EntityId id, world::EffectComponent& c) { if (c.effect.id == e.open) players.push_back(id); });
        for (const ecs::EntityId id : players)
        {
            world::EffectComponent& c = m_scene.registry().get<world::EffectComponent>(id);
            if (!m_playing && e.repeat && c.done) c.restart = true;
        }
        const f32 sideW = 236.0f * s;
        m_ui.beginPanel("##effectSide", { rest.x, rest.y, sideW, rest.h }, true, rgba(24, 25, 29));
        const f32 third = (m_ui.availableWidth() - 8) / 3.0f;
        if (m_ui.button("Save##effect", { third, 0 })) saveEffects();
        m_ui.sameLine(4);
        if (m_ui.button("Undo##effect", { third, 0 })) step(false);
        m_ui.sameLine(4);
        if (m_ui.button("Redo##effect", { third, 0 })) step(true);
        if (!f.error.empty()) m_ui.textWrapped(f.error, rgba(245, 115, 95));
        if (players.empty())
        {
            if (m_ui.button("Put It in the Scene", { m_ui.availableWidth(), 0 })) placeEffect(e.open, m_viewports[0].camera.position + m_viewports[0].camera.forward() * 5.0f);
            m_ui.tooltip("It plays there while you change it. You can also drag it out of the Content Browser.");
        }
        else
        {
            if (m_ui.button("Play Again##effect", { m_ui.availableWidth() * 0.5f, 0 })) for (const ecs::EntityId id : players) m_scene.registry().get<world::EffectComponent>(id).restart = true;
            m_ui.sameLine(6);
            m_ui.checkbox("Repeat", e.repeat);
            m_ui.tooltip("Here in the editor: one that plays once starts again when it is over.");
        }

        m_ui.textDim("Layers");
        f.layer = std::clamp(f.layer, 0, (std::max)(static_cast<i32>(f.doc.layers.size()) - 1, 0));
        for (usize i = 0; i < f.doc.layers.size(); ++i)
        {
            Layer& l = f.doc.layers[i];
            m_ui.pushId(i + 1);
            if (m_ui.iconButton("##on", ui::Icon::Eye, l.on, l.on ? "On" : "Off")) { l.on = !l.on; changed = true; }
            m_ui.sameLine(4);
            std::string mark;
            if (asset && i < asset->programs.size() && !m_renderer->particles().effectReady(*asset->programs[i]))
            {
                const u64 h = asset->programs[i]->hash;
                if (!e.problems.contains(h)) if (const std::string why = m_renderer->particles().effectError(*asset->programs[i]); !why.empty()) e.problems[h] = why;
                mark = e.problems.contains(h) ? "  (error)" : "  ...";
            }
            if (m_ui.selectable(l.name + mark, f.layer == static_cast<i32>(i))) { f.layer = static_cast<i32>(i); e.key = -1; }
            m_ui.popId();
        }
        const f32 quarter = (m_ui.availableWidth() - 12) / 4.0f;
        const auto freeName = [&](const std::string& want) {
            std::string n = want;
            for (u32 i = 2; std::ranges::any_of(f.doc.layers, [&](const Layer& l) { return l.name == n; }); ++i) n = std::format("{} {}", want, i);
            return n; };
        if (m_ui.button("Add##layer", { quarter, 0 })) { Layer l = sampleEffect({}).layers[0]; l.name = freeName("Layer"); f.doc.layers.push_back(l); f.layer = static_cast<i32>(f.doc.layers.size()) - 1; changed = true; }
        m_ui.sameLine(4);
        const bool any = !f.doc.layers.empty();
        if (m_ui.button("Copy##layer", { quarter, 0 }) && any) { Layer l = f.doc.layers[static_cast<usize>(f.layer)]; l.name = freeName(l.name); f.doc.layers.insert(f.doc.layers.begin() + f.layer + 1, l); ++f.layer; changed = true; }
        m_ui.sameLine(4);
        if (m_ui.button("Up##layer", { quarter, 0 }) && f.layer > 0) { std::swap(f.doc.layers[static_cast<usize>(f.layer)], f.doc.layers[static_cast<usize>(f.layer) - 1]); --f.layer; changed = true; }
        m_ui.tooltip("Later layers are drawn over earlier ones.");
        m_ui.sameLine(4);
        if (m_ui.button("Delete##layer", { quarter, 0 }) && any) { f.doc.layers.erase(f.doc.layers.begin() + f.layer); f.layer = (std::max)(f.layer - 1, 0); changed = true; }

        m_ui.spacing();
        changed = m_ui.checkbox("Loops", f.doc.loops) || changed;
        changed = m_ui.dragFloat(f.doc.loops ? "Round (s)" : "Duration (s)", f.doc.duration, 0.01f, 0.01f, 3600, "{:.2f}") || changed;
        m_ui.tooltip("Bursts come again in every round. Curves of the Spawn and Start blocks run over this time.");
        changed = m_ui.dragFloat("Prewarm (s)", f.doc.prewarm, 0.02f, 0, 10, "{:.2f}") || changed;
        m_ui.tooltip("Has run for so long when it appears: a fire that burns already.");
        changed = m_ui.dragFloat("Range (m)", f.doc.range, 0.5f, 0, 100000, "{:.0f}") || changed;
        m_ui.tooltip("Farther from the camera nothing new appears. 0: everywhere.");
        m_ui.spacing();
        m_ui.textDim("Gamepads Feel It");
        m_ui.tooltip("T26.13: when it begins, and at each round of one that loops. Scripts can do it too: vibrate(low, high, seconds, radius).");
        changed = m_ui.dragFloat("Heavy Motor", f.doc.feltLow, 0.01f, 0, 1, "{:.2f}") || changed;
        changed = m_ui.dragFloat("Light Motor", f.doc.feltHigh, 0.01f, 0, 1, "{:.2f}") || changed;
        if (f.doc.feltLow > 0.0f || f.doc.feltHigh > 0.0f)
        {
            changed = m_ui.dragFloat("For (s)", f.doc.feltSeconds, 0.01f, 0.01f, 60, "{:.2f}") || changed;
            changed = m_ui.dragFloat("Radius (m)##felt", f.doc.feltRadius, 0.2f, 0, 10000, "{:.1f}") || changed;
            m_ui.tooltip("Weaker with the way from the player, and nothing beyond it. 0: the same everywhere.");
        }

        m_ui.spacing();
        m_ui.textDim("Parameters");
        m_ui.tooltip("Values that each entity can have its own of, and scripts can change: setEffectValue(entity, \"name\", value)");
        i32 drop = -1;
        for (usize i = 0; i < f.doc.parameters.size(); ++i)
        {
            Parameter& p = f.doc.parameters[i];
            m_ui.pushId(1000 + i);
            m_ui.leaveRight(26.0f * s);
            std::string name = p.name;
            if (m_ui.inputText("Name", name) && !name.empty() && !f.doc.parameter(name) && name.find_first_of("=;") == std::string::npos)
            {
                for (Layer& l : f.doc.layers) for (Block& b : l.blocks) for (Value& v : b.values) if (v.kind == ValueKind::Parameter && v.text == p.name) v.text = name;
                p.name = name;
                changed = true;
            }
            m_ui.leaveRight(0);
            m_ui.sameLine(4);
            if (m_ui.button("x", { 22.0f * s, 0 })) drop = static_cast<i32>(i);
            m_ui.tooltip("Remove");
            if (p.type == FieldType::Number) { if (m_ui.dragFloat("Usually", p.value.x, 0.01f)) { p.value = same(p.value.x); changed = true; } }
            else
            {
                Vec3 x = p.value.xyz();
                if (p.type == FieldType::Color ? m_ui.colorEdit("Usually", x) : m_ui.dragFloat3("Usually", x, 0.01f)) { p.value = Vec4(x, 1.0f); changed = true; }
            }
            m_ui.popId();
        }
        if (drop >= 0) { f.doc.parameters.erase(f.doc.parameters.begin() + drop); changed = true; }
        if (m_ui.button("Add Parameter", { m_ui.availableWidth(), 0 })) m_ui.openPopup("##newParameter");
        if (m_ui.beginPopup("##newParameter", 140.0f * s))
        {
            for (const auto& [label, type] : { std::pair{ "Number", FieldType::Number }, { "Colour", FieldType::Color }, { "Vector", FieldType::Vector } })
                if (m_ui.menuItem(label))
                {
                    std::string n = type == FieldType::Number ? "amount" : type == FieldType::Color ? "colour" : "direction";
                    const std::string base = n;
                    for (u32 i = 2; f.doc.parameter(n); ++i) n = std::format("{}{}", base, i);
                    f.doc.parameters.push_back({ n, type, { 1, 1, 1, 1 } });
                    changed = true;
                }
            m_ui.endPopup();
        }
        m_ui.endPanel();

        // ---- the blocks of the layer, in five columns ----
        if (any)
        {
            Layer& layer = f.doc.layers[static_cast<usize>(f.layer)];
            const Rect work{ rest.x + sideW + gap, rest.y, rest.w - sideW - gap, rest.h };
            const f32 top = m_ui.frameHeight() + 10.0f * s;
            m_ui.beginPanel("##layerHead", { work.x, work.y, work.w * 0.5f, top }, false, 0);
            std::string name = layer.name;
            if (m_ui.inputText("Layer", name) && !name.empty() && freeName(name) == name)
            {
                for (Layer& l : f.doc.layers) for (Block& b : l.blocks) for (usize i = 0; i < b.values.size(); ++i) if (b.info->fields[i].type == FieldType::Layer && b.values[i].text == layer.name) b.values[i].text = name;
                layer.name = name;
                changed = true;
            }
            m_ui.endPanel();
            m_ui.beginPanel("##layerMost", { work.x + work.w * 0.5f, work.y, work.w * 0.5f, top }, false, 0);
            i32 most = static_cast<i32>(layer.most);
            if (m_ui.dragInt("Most at Once", most, 4.0f, 64, 65536)) { layer.most = static_cast<u32>(std::clamp(most, 64, 65536)); changed = true; }
            m_ui.tooltip("Memory for so many particles. Emitting stops while all of them are alive.");
            m_ui.endPanel();
            f32 y = work.y + top;
            if (asset && static_cast<usize>(f.layer) < asset->programs.size())
                if (const auto p = e.problems.find(asset->programs[static_cast<usize>(f.layer)]->hash); p != e.problems.end())
                {
                    const f32 h = m_ui.frameHeight() * 2.4f;
                    m_ui.beginPanel("##problem", { work.x, y, work.w, h }, true, rgba(58, 26, 24));
                    m_ui.textWrapped(p->second, rgba(245, 135, 115));
                    m_ui.endPanel();
                    y += h + gap;
                }

            // A stage without blocks gets less room.
            f32 shares[5]{}, sum = 0.0f, x = work.x;
            for (u32 i = 0; i < 5; ++i) sum += shares[i] = std::ranges::any_of(layer.blocks, [&](const Block& b) { return static_cast<u32>(b.info->stage) == i; }) ? 1.0f : 0.55f;
            const f32 ratio = std::exchange(m_ui.style().labelWidthRatio, 0.56f);
            i32 remove = -1, move = -1, copy = -1, by = 0;
            for (u32 stage = 0; stage < 5; ++stage)
            {
                m_ui.beginPanel(std::format("##stage{}", stage), { x, y, (work.w - gap * 4) * shares[stage] / sum, work.bottom() - y }, true, rgba(24, 25, 29));
                x += (work.w - gap * 4) * shares[stage] / sum + gap;
                if (m_ui.button(std::format("+ {}", kStages[stage]), { m_ui.availableWidth(), 0 })) m_ui.openPopup("##add");
                m_ui.tooltip(kStageTips[stage]);
                if (m_ui.beginPopup("##add", 190.0f * s))
                {
                    for (const BlockInfo& b : blockInfos())
                    {
                        if (static_cast<u32>(b.stage) != stage) continue;
                        if (m_ui.menuItem(b.label)) { layer.blocks.push_back(makeBlock(b.name)); changed = true; }
                        if (!b.tooltip.empty()) m_ui.tooltip(b.tooltip);
                    }
                    m_ui.endPopup();
                }
                for (usize bi = 0; bi < layer.blocks.size(); ++bi)
                {
                    Block& b = layer.blocks[bi];
                    if (static_cast<u32>(b.info->stage) != stage) continue;
                    m_ui.pushId(bi + 1);
                    bool gone = false;
                    const bool open = m_ui.collapsingHeader(std::string(b.info->label) + (b.on ? "" : "  (off)"), true, &gone);
                    if (gone) remove = static_cast<i32>(bi);
                    if (m_ui.beginContextPopup("##block"))
                    {
                        if (m_ui.menuItem(b.on ? "Turn Off" : "Turn On")) { b.on = !b.on; changed = true; }
                        if (m_ui.menuItem("Move Up")) { move = static_cast<i32>(bi); by = -1; }
                        if (m_ui.menuItem("Move Down")) { move = static_cast<i32>(bi); by = 1; }
                        if (m_ui.menuItem("Duplicate")) copy = static_cast<i32>(bi);
                        if (m_ui.menuItem("Remove")) remove = static_cast<i32>(bi);
                        m_ui.endPopup();
                    }
                    if (open)
                        for (usize i = 0; i < b.info->fields.size(); ++i)
                        {
                            m_ui.pushId(100 + i);
                            changed = drawEffectValue(e, f.doc, layer, b.info->stage, b.info->fields[i], b.values[i]) || changed;
                            m_ui.popId();
                        }
                    m_ui.popId();
                }
                m_ui.endPanel();
            }
            m_ui.style().labelWidthRatio = ratio;
            if (move >= 0)  // to the next one of its stage
            {
                const Stage stage = layer.blocks[static_cast<usize>(move)].info->stage;
                for (i32 to = move + by; to >= 0 && to < static_cast<i32>(layer.blocks.size()); to += by)
                    if (layer.blocks[static_cast<usize>(to)].info->stage == stage) { std::swap(layer.blocks[static_cast<usize>(move)], layer.blocks[static_cast<usize>(to)]); changed = true; break; }
            }
            if (copy >= 0) { const Block b = layer.blocks[static_cast<usize>(copy)]; layer.blocks.insert(layer.blocks.begin() + copy + 1, b); changed = true; }
            if (remove >= 0) { layer.blocks.erase(layer.blocks.begin() + remove); changed = true; }
        }

        if (changed)
        {
            std::string text = writeEffect(f.doc), error;
            if (!std::exchange(f.kept, true))  // one step for each press of the mouse
            {
                f.undo.push_back(f.text);
                if (f.undo.size() > 200) f.undo.erase(f.undo.begin());
                f.redo.clear();
            }
            f.text = std::move(text);
            (void)updateEffectAsset(*m_assets, e.open, f.text, error);
        }
        if (!e.hasKeys || m_ui.wantsKeyboard() || m_flying) return;
        if (in.ctrl && in.pressed('S')) saveEffects();
        else if (in.ctrl && in.pressed('Z')) step(in.shift);
        else if (in.ctrl && in.pressed('Y')) step(true);
    }

    bool EditorApp::drawEffectValue(EffectEdit& e, const Effect& doc, const Layer& layer, Stage stage, const FieldInfo& info, Value& v)
    {
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale;
        const std::string label(info.label);
        const auto tip = [&] { m_ui.tooltip(info.tooltip.empty() ? info.label : info.tooltip); };
        bool changed = false;
        const auto asset = [&](reflect::AssetKind kind) {
            reflect::AssetRef ref{ v.text.empty() ? 0 : m_assets->resolve(v.text, kind) };
            if (drawAssetPicker(label, ref, kind)) { v.text = ref.id ? m_assets->pathOf(ref.id) : std::string(); changed = true; }
            tip(); };
        switch (info.type)
        {
            case FieldType::Flag: { bool on = v.a.x != 0.0f; if (m_ui.checkbox(label, on)) { v.a = same(on ? 1.0f : 0.0f); changed = true; } tip(); return changed; }
            case FieldType::Text: if (m_ui.inputText("##" + label, v.text, true)) changed = true; tip(); return changed;
            case FieldType::Texture: asset(reflect::AssetKind::Texture); return changed;
            case FieldType::Mesh: asset(reflect::AssetKind::Mesh); return changed;
            case FieldType::Material: asset(reflect::AssetKind::Material); return changed;
            case FieldType::Choice:
            case FieldType::Layer:
            {
                std::vector<std::string> names = info.type == FieldType::Choice ? split(info.choices) : std::vector<std::string>{ "(none)" };
                if (info.type == FieldType::Layer) for (const Layer& l : doc.layers) if (&l != &layer) names.push_back(l.name);
                const auto it = std::ranges::find(names, v.text);
                i32 at = it == names.end() ? 0 : static_cast<i32>(it - names.begin());
                if (m_ui.combo(label, at, names)) { v.text = info.type == FieldType::Layer && at == 0 ? std::string() : names[static_cast<usize>(at)]; changed = true; }
                tip();
                return changed;
            }
            default: break;
        }

        const FieldType type = info.type;
        const auto edit = [&](const std::string& name, Vec4& x) {
            if (type == FieldType::Number)
            {
                const char* format = info.speed < 0.005f ? "{:.4f}" : info.speed < 0.2f ? "{:.3f}" : "{:.1f}";
                if (!m_ui.dragFloat(name, x.x, info.speed, info.low, info.high, format)) return false;
                x = same(x.x);
                return true;
            }
            Vec3 t = x.xyz();
            if (type == FieldType::Vector) m_ui.text(name);  // three numbers need the whole width
            if (!(type == FieldType::Color ? m_ui.colorEdit(name, t) : m_ui.dragFloat3("##" + name, t, info.speed, info.low, info.high))) return false;
            x = Vec4(t, 1.0f);
            return true;
        };
        // The kind of the value is chosen at the right.
        const f32 kindW = 22.0f * s;
        const auto kindButton = [&] {
            static constexpr const char* kSigns[] = { "=", "~", "/", "P" };
            m_ui.leaveRight(0);
            m_ui.sameLine(4);
            if (m_ui.button(std::format("{}##kind", kSigns[static_cast<u32>(v.kind)]), { kindW, 0 })) m_ui.openPopup("##kinds");
            m_ui.tooltip("= one value, ~ random between two, / a curve, P a parameter");
            if (m_ui.beginPopup("##kinds", 170.0f * s))
            {
                ValueKind to = v.kind;
                if (m_ui.menuItem("One Value", {}, v.kind == ValueKind::Fixed)) to = ValueKind::Fixed;
                if (m_ui.menuItem("Random Between", {}, v.kind == ValueKind::Random)) to = ValueKind::Random;
                if (m_ui.menuItem(stage == Stage::Spawn || stage == Stage::Start ? "Curve over the Round" : "Curve over Its Life", {}, v.kind == ValueKind::Curve)) to = ValueKind::Curve;
                if (m_ui.menuItem("Parameter", {}, v.kind == ValueKind::Parameter, !doc.parameters.empty())) to = ValueKind::Parameter;
                if (to != v.kind)
                {
                    const Vec4 was = v.kind == ValueKind::Parameter ? same(1) : v.kind == ValueKind::Curve ? v.at(0.5f) : v.a;
                    v.kind = to;
                    v.a = v.b = was;
                    v.text.clear();
                    v.keys.clear();
                    if (to == ValueKind::Curve) v.keys = { { 0, was }, { 1, was } };
                    if (to == ValueKind::Parameter)
                    {
                        v.a = same(1);
                        for (const Parameter& p : doc.parameters) if (v.text.empty() || p.type == type) { v.text = p.name; if (p.type == type) break; }
                    }
                    changed = true;
                }
                m_ui.endPopup();
            }
        };
        m_ui.leaveRight(kindW + 4);
        switch (v.kind)
        {
            case ValueKind::Fixed: changed = edit(label, v.a); tip(); kindButton(); break;
            case ValueKind::Random:
                changed = edit(label, v.a);
                tip();
                kindButton();
                m_ui.leaveRight(kindW + 4);
                changed = edit("   to", v.b) || changed;
                m_ui.leaveRight(0);
                break;
            case ValueKind::Parameter:
            {
                std::vector<std::string> names;
                for (const Parameter& p : doc.parameters) names.push_back(p.name);
                const auto it = std::ranges::find(names, v.text);
                i32 at = it == names.end() ? -1 : static_cast<i32>(it - names.begin());
                if (m_ui.combo(label, at, names) && at >= 0) { v.text = names[static_cast<usize>(at)]; changed = true; }
                tip();
                kindButton();
                m_ui.leaveRight(kindW + 4);
                changed = edit("   times", v.a) || changed;
                m_ui.leaveRight(0);
                break;
            }
            case ValueKind::Curve:
            {
                const u32 who = m_ui.id("curve");
                m_ui.leaveRight(kindW + 4);
                const f32 h = (type == FieldType::Color ? 26.0f : 58.0f) * s;
                m_ui.text(label);
                tip();
                m_ui.sameLine(0);
                m_ui.setCursor({ m_ui.contentRegion().x, m_ui.cursor().y });
                (void)m_ui.allocate(m_ui.availableWidth(), m_ui.frameHeight());
                kindButton();
                const Rect r = m_ui.allocate(m_ui.availableWidth(), h);
                m_ui.mark(label + " curve", r);
                ui::DrawList& dl = m_ui.draw();
                const platform::InputState& in = m_window->input();
                f32 low = 0.0f, high = 1e-3f;
                for (const Key& k : v.keys) for (const f32 x : { k.value.x, k.value.y, k.value.z }) { low = (std::min)(low, x); high = (std::max)(high, x); }
                const f32 room = (high - low) * 0.12f;
                high += room;
                if (low < 0.0f) low -= room;
                const auto xOf = [&](f32 t) { return r.x + 4 + t * (r.w - 8); };
                const auto yOf = [&](f32 x) { return r.bottom() - 4 - (x - low) / (high - low) * (r.h - 8); };
                dl.rectFilled(r, st.frameBg);
                constexpr u32 kParts = 48;
                if (type == FieldType::Color)
                    for (u32 i = 0; i < kParts; ++i) dl.rectFilled({ r.x + 4 + (r.w - 8) * static_cast<f32>(i) / kParts, r.y + 3, (r.w - 8) / kParts + 1, r.h - 12 * s }, shown(v.at((static_cast<f32>(i) + 0.5f) / kParts)));
                else
                    for (u32 axis = 0; axis < (type == FieldType::Number ? 1u : 3u); ++axis)
                    {
                        const auto part = [&](const Vec4& x) { return axis == 0 ? x.x : axis == 1 ? x.y : x.z; };
                        const u32 color = type == FieldType::Number ? st.accent : axis == 0 ? st.axisX : axis == 1 ? st.axisY : st.axisZ;
                        for (u32 i = 0; i < kParts; ++i)
                        {
                            const f32 a = static_cast<f32>(i) / kParts, b = static_cast<f32>(i + 1) / kParts;
                            dl.line({ xOf(a), yOf(part(v.at(a))) }, { xOf(b), yOf(part(v.at(b))) }, color, 1.5f * s);
                        }
                    }
                const bool mine = e.curve == who;
                i32 over = -1;
                for (usize i = 0; i < v.keys.size(); ++i)
                {
                    const Vec2 p{ xOf(v.keys[i].at), type == FieldType::Color ? r.bottom() - 6 * s : yOf(v.keys[i].value.x) };
                    if (std::abs(in.mouseX - p.x) < 7 * s && (type != FieldType::Number || std::abs(in.mouseY - p.y) < 8 * s) && m_ui.isHovering(r)) over = static_cast<i32>(i);
                    dl.circleFilled(p, 4.0f * s, mine && e.key == static_cast<i32>(i) ? st.accent : rgba(210, 212, 220), 12);
                }
                const f32 t = std::clamp((in.mouseX - r.x - 4) / (r.w - 8), 0.0f, 1.0f);
                if (m_ui.isHovering(r))
                {
                    if (in.mousePressed[0] && over >= 0) { e.curve = who; e.key = over; e.dragKey = true; e.mouseX = in.mouseX; e.mouseY = in.mouseY; }
                    else if (in.mouseDoubleClicked[0] && v.keys.size() < 16)
                    {
                        const Key k{ t, type == FieldType::Number ? same(low + (r.bottom() - 4 - in.mouseY) / (r.h - 8) * (high - low)) : v.at(t) };
                        const auto at = std::ranges::upper_bound(v.keys, t, {}, &Key::at);
                        e.key = static_cast<i32>(at - v.keys.begin());
                        e.curve = who;
                        v.keys.insert(at, k);
                        changed = true;
                    }
                    else if (in.mousePressed[1] && over >= 0 && v.keys.size() > 1) { v.keys.erase(v.keys.begin() + over); e.key = -1; changed = true; }
                    if (over < 0 && in.mousePressed[0]) { e.curve = who; e.key = -1; }
                    m_ui.mark(label + " end", { xOf(1) - 1, r.y, 2, r.h });
                }
                if (mine && e.key >= 0 && e.key < static_cast<i32>(v.keys.size()))
                {
                    Key& k = v.keys[static_cast<usize>(e.key)];
                    if (e.dragKey && in.mouseDown[0] && (in.mouseX != e.mouseX || in.mouseY != e.mouseY))
                    {
                        const f32 from = e.key > 0 ? v.keys[static_cast<usize>(e.key) - 1].at : 0.0f, to = e.key + 1 < static_cast<i32>(v.keys.size()) ? v.keys[static_cast<usize>(e.key) + 1].at : 1.0f;
                        k.at = std::clamp(t, from, to);
                        if (type == FieldType::Number)
                        {
                            k.value.x -= (in.mouseY - e.mouseY) / (r.h - 8) * (high - low);
                            if (info.low < info.high) k.value.x = std::clamp(k.value.x, info.low, info.high);
                            k.value = same(k.value.x);
                        }
                        e.mouseX = in.mouseX;
                        e.mouseY = in.mouseY;
                        changed = true;
                    }
                    changed = edit("   key", k.value) || changed;
                    if (m_ui.dragFloat("   at", k.at, 0.005f, 0, 1, "{:.2f}")) { std::ranges::stable_sort(v.keys, {}, &Key::at); changed = true; }
                    m_ui.tooltip("Double-click adds a key, a right click removes one.");
                }
                break;
            }
        }
        m_ui.leaveRight(0);
        return changed;
    }
}
