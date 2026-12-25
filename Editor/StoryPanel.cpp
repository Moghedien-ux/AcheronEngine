// The "Story" tab (T24.3): the quests and cutscenes of Content/Stories. A quest is shown as its stages with the ways between them, and
// while playing where the player is. A cutscene is a timeline: keys, the way the entities take, a preview in the viewport.
// Docs/Gameplay/Phase24.md, section T24.3.
#include "EditorApp.h"
#include "GraphCanvas.h"
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Story/Story.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace acheron::editor
{
    using ui::Rect;
    using ui::rgba;

    namespace
    {
        JsonValue::Array& arrayOf(JsonValue& v) { if (!v.isArray()) v = JsonValue::Array{}; return const_cast<JsonValue::Array&>(v.asArray()); }
        JsonValue::Object& objectOf(JsonValue& v) { if (!v.isObject()) v = JsonValue::Object{}; return const_cast<JsonValue::Object&>(v.asObject()); }
        // "tracks/0/fields/1/keys"
        JsonValue& at(JsonValue& root, std::string_view path)
        {
            JsonValue* v = &root;
            while (!path.empty())
            {
                const usize slash = path.find('/');
                const std::string_view part = path.substr(0, slash);
                path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
                if (std::isdigit(static_cast<u8>(part[0])))
                {
                    JsonValue::Array& a = arrayOf(*v);
                    const usize i = static_cast<usize>(std::atoi(std::string(part).c_str()));
                    if (i >= a.size()) a.resize(i + 1);
                    v = &a[i];
                }
                else v = &objectOf(*v)[std::string(part)];
            }
            return *v;
        }
        JsonValue threeOf(const Vec3& v)
        {
            const auto r = [](f32 x) { return JsonValue(std::round(static_cast<f64>(x) * 1000.0) / 1000.0); };
            return JsonValue(JsonValue::Array{ r(v.x), r(v.y), r(v.z) });
        }
        JsonValue rounded(f32 x) { return JsonValue(std::round(static_cast<f64>(x) * 1000.0) / 1000.0); }

        // What can be set on a key. type: n number, v three numbers, b yes or no, s text, e entity, a sound, c animation, x value of any kind
        struct Part { char row; const char* key; const char* label; char type; f32 usual, speed, lo, hi; const char* tip; };
        constexpr Part kParts[] = {
            { 'k', "pos", "Position", 'v', 0, 0.02f, 0, 0, "" }, { 'k', "lookAt", "Looks At", 'v', 0, 0.02f, 0, 0, "" }, { 'k', "fov", "Field of View", 'n', 60, 0.2f, 5, 150, "Degrees" },
            { 'k', "cut", "Jump Here", 'b', 0, 0, 0, 0, "No way from the key before to this one: a new shot" },
            { 'k', "timeOfDay", "Hour", 'n', -1, 0.05f, -1, 24, "The time of day; -1: the scene keeps its own" },
            { 'k', "focusDistance", "Focus", 'n', -1, 0.05f, -1, 10000, "Metres to what is sharp; -1: everything is" }, { 'k', "fStop", "F-Stop", 'n', -1, 0.05f, -1, 32, "Small = little is sharp. Needs Focus" },
            { 'm', "pos", "Position", 'v', 0, 0.02f, 0, 0, "" }, { 'm', "rot", "Rotation", 'v', 0, 0.5f, 0, 0, "Degrees" }, { 'm', "scale", "Scale", 'v', 1, 0.01f, 0, 0, "" },
            { 'm', "stop", "Rests Here", 'b', 0, 0, 0, 0, "It slows down to stand still for a moment" }, { 'm', "even", "Even Speed", 'b', 0, 0, 0, 0, "In a straight line to the next key" },
            { 'f', "value", "Value", 'x', 0, 0.02f, 0, 0, "" }, { 'f', "stop", "Rests Here", 'b', 0, 0, 0, 0, "" }, { 'f', "even", "Even Speed", 'b', 0, 0, 0, 0, "" },
            { 'c', "clip", "Animation", 'c', 0, 0, 0, 0, "" }, { 'c', "bone", "From Bone On", 's', 0, 0, 0, 0, "Only this bone and what hangs on it; empty: the whole body" }, { 'c', "rate", "Speed", 'n', 1, 0.01f, 0.01f, 20, "" },
            { 'c', "fade", "Fade In", 'n', 0.2f, 0.01f, 0, 10, "Seconds" }, { 'c', "stays", "Stays", 'b', 0, 0, 0, 0, "Its last pose stays after the scene" },
            { 's', "sound", "Sound", 'a', 0, 0, 0, 0, "" }, { 's', "at", "Comes From", 'e', 0, 0, 0, 0, "Empty: from the camera" }, { 's', "volume", "Volume", 'n', 0.8f, 0.01f, 0, 4, "" },
            { 'l', "who", "Who", 'e', 0, 0, 0, 0, "An entity, or any name" }, { 'l', "text", "Says", 's', 0, 0, 0, 0, "" }, { 'l', "seconds", "Seconds", 'n', 3, 0.02f, 0, 600, "" },
            { 'g', "to", "To", 'e', 0, 0, 0, 0, "Empty: to all who listen" }, { 'g', "message", "Message", 's', 0, 0, 0, 0, "on name(value) in its script" }, { 'g', "value", "Value", 'x', 0, 0, 0, 0, "" },
            { 'd', "value", "Black", 'n', 0, 0.01f, 0, 1, "1: nothing is seen" } };

        struct Row { std::string label, list; char kind; };  // list: where its keys are
        u32 colorOf(char kind)
        {
            switch (kind)
            {
                case 'k': return rgba(232, 128, 36);
                case 'm': return rgba(90, 170, 240);
                case 'f': return rgba(240, 210, 90);
                case 'c': return rgba(130, 205, 120);
                case 'l': return rgba(215, 215, 225);
                case 's': return rgba(200, 130, 230);
                case 'g': return rgba(240, 120, 130);
                default: return rgba(150, 150, 160);
            }
        }
        f32 rulerStep(f32 pixels, f32 apart) { for (const f32 s : { 0.1f, 0.2f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f }) if (s * pixels >= apart) return s; return 300.0f; }
    }

    struct EditorApp::StoryEdit
    {
        struct File
        {
            u64 id{ 0 };
            JsonValue doc;
            std::string saved, error;
            std::vector<std::string> undo, redo;
            bool dirty{ false }, kept{ false }, askClose{ false };
            [[nodiscard]] std::string text() const { return json::write(doc); }
            void keep()  // before every change; one step for each press of the mouse
            {
                if (std::exchange(kept, true)) return;
                undo.push_back(text());
                if (undo.size() > 200) undo.erase(undo.begin());
                redo.clear();
            }
        };
        std::map<std::string, File> files;  // the cutscenes that were opened
        std::string open;                   // also a quest
        std::string row;                    // of the selected key: its list
        i32 key{ -1 };
        std::string stage;                  // of the quest
        bool hasKeys{ false }, seen{ false };
        // timeline
        f32 time{ 0.0f }, first{ 0.0f }, pixels{ 80.0f };
        bool fit{ true }, running{ false }, dragKey{ false }, dragTime{ false };
        f32 grab{ 0.0f };
        // preview
        bool preview{ true }, through{ false }, changed{ true };
        f32 shown{ -1.0f };                 // the time that is on the stage
        story::CinematicSequence sequence;
        story::SequenceStage stageHand;
        std::vector<std::string> problems;
        std::string playNext;

        [[nodiscard]] File* now() { const auto it = files.find(open); return it == files.end() ? nullptr : &it->second; }
        void touched(File& f) { f.dirty = f.text() != f.saved; f.askClose = false; changed = true; }
        void step(File& f, bool forward)
        {
            auto& from = forward ? f.redo : f.undo;
            if (from.empty()) return;
            (forward ? f.undo : f.redo).push_back(f.text());
            if (auto j = JsonValue::parse(from.back())) f.doc = std::move(*j);
            from.pop_back();
            key = -1;
            touched(f);
        }
    };

    bool EditorApp::storyHasKeys() const { return m_bottomTab == kStoryTab && m_storyEdit && m_storyEdit->hasKeys && m_storyEdit->now(); }

    // ---- files -----------------------------------------------------------------------------------------------------------
    void EditorApp::openStory(u64 assetId)
    {
        const content::ScriptAsset* asset = m_assets->script(assetId);
        if (!asset) return;
        if (!m_storyEdit) m_storyEdit = std::make_shared<StoryEdit>();
        StoryEdit& e = *m_storyEdit;
        m_bottomTab = kStoryTab;
        if (e.open == asset->path) return;
        dropCutPreview();
        e.open = asset->path;
        e.key = -1;
        e.row.clear();
        e.stage.clear();
        e.time = 0.0f;
        e.running = false;
        e.fit = e.changed = true;
        if (!asset->path.ends_with(story::kSequenceExtension) || e.files.contains(asset->path)) return;
        StoryEdit::File& f = e.files[asset->path];
        f.id = assetId;
        if (auto j = JsonValue::parse(asset->source); j && j->isObject()) f.doc = std::move(*j);
        else f.error = j ? "This is no cutscene." : j.error();
        f.saved = f.text();
    }

    void EditorApp::createStory(bool quest)
    {
        const std::string extension(quest ? story::kQuestExtension : story::kSequenceExtension);
        const std::filesystem::path folder = std::filesystem::path(m_assets->contentRoot()) / "Content/Stories";
        std::error_code ec;
        std::string name;
        for (u32 i = 1; name.empty() || std::filesystem::exists(folder / (name + extension), ec); ++i) name = std::format("{}{}", quest ? "Quest" : "Cutscene", i);
        const std::string path = "Content/Stories/" + name + extension;
        std::string text;
        if (quest) text = story::questTemplate(name);
        else
        {
            JsonValue doc{ JsonValue::Object{ { "duration", 8 }, { "blendIn", 0.5 }, { "blendOut", 0.5 } } };
            arrayOf(objectOf(doc)["keys"]).push_back(cameraKey(0.0f));
            text = json::write(doc);
        }
        if (!graphWriteFileAtomic((folder / (name + extension)).string(), text)) { notify(std::format("Cannot write {}", path)); return; }
        if (const u64 id = m_assets->resolve(path, reflect::AssetKind::Script)) openStory(id);
        else notify(std::format("Cannot read {}", path));
    }

    void EditorApp::saveStories()
    {
        if (!m_storyEdit) return;
        for (auto& [path, f] : m_storyEdit->files)
        {
            if (!f.dirty || !f.error.empty()) continue;
            content::ScriptAsset* asset = m_assets->script(f.id);
            const std::string text = f.text();
            const std::string disk = asset && !asset->filePath.empty() ? asset->filePath : (std::filesystem::path(m_assets->contentRoot()) / path).string();
            if (!graphWriteFileAtomic(disk, text)) { notify(std::format("Cannot write {}", path)); ACH_LOG_WARN("Story", "Cannot write '{}'.", disk); continue; }
            if (asset) asset->source = text;
            f.saved = text;
            f.dirty = false;
            notify(std::format("Saved {}", path));
        }
    }

    JsonValue EditorApp::cameraKey(f32 time) const
    {
        const EditorCamera& c = m_viewports[0].camera;
        const Vec3 at = c.position.toFloat();
        return JsonValue(JsonValue::Object{ { "t", rounded(time) }, { "pos", threeOf(at) }, { "lookAt", threeOf(at + c.forward() * 5.0f) }, { "fov", rounded(c.fovDegrees) } });
    }

    // ---- preview ---------------------------------------------------------------------------------------------------------
    // The entities stand where the cutscene has them only while it is looked at. What is saved, undone or played is the scene as it
    // was: serializeDocument() puts it back for a moment.
    void EditorApp::dropCutPreview()
    {
        if (!m_storyEdit || !m_storyEdit->stageHand.bound()) return;
        m_storyEdit->stageHand.restore(m_scene);
        m_storyEdit->stageHand.clear();
        m_storyEdit->shown = -1.0f;
        m_storyEdit->changed = true;
        m_scene.updateTransforms();
    }
    void EditorApp::forgetCutPreview()  // another scene is about to take its place
    {
        if (!m_storyEdit) return;
        m_storyEdit->stageHand.clear();
        m_storyEdit->shown = -1.0f;
        m_storyEdit->changed = true;
    }
    void EditorApp::withoutCutPreview(const std::function<void()>& fn) const
    {
        if (!m_storyEdit || !m_storyEdit->stageHand.bound()) { fn(); return; }
        world::Scene& scene = const_cast<world::Scene&>(m_scene);
        story::SequenceStage now;
        now.bind(m_storyEdit->sequence, scene);
        m_storyEdit->stageHand.restore(scene);
        fn();
        now.restore(scene);
    }

    void EditorApp::previewCutscene(f32 dt)
    {
        if (!m_storyEdit) return;
        StoryEdit& e = *m_storyEdit;
        if (m_playing)
        {
            if (!e.playNext.empty() && m_entities.running() && m_entities.time() > 0.1) (void)m_game->story().playCutscene(std::exchange(e.playNext, {}));
            return;
        }
        StoryEdit::File* f = e.now();
        if (m_bottomTab != kStoryTab || !f || !f->error.empty() || !e.preview) { dropCutPreview(); return; }
        if (e.changed)
        {
            if (e.stageHand.bound()) e.stageHand.restore(m_scene);
            e.stageHand.clear();
            story::CinematicSequence next;
            std::string error;
            e.problems.clear();
            if (!next.read(f->doc, error)) { e.problems.push_back(error); e.changed = false; return; }
            e.sequence = std::move(next);
            e.stageHand.bind(e.sequence, m_scene, &e.problems);
            e.changed = false;
            e.shown = -1.0f;
        }
        if (!e.stageHand.bound()) return;
        if (e.running)
        {
            e.time += dt;
            if (e.time >= e.sequence.duration) { e.time = e.sequence.duration; e.running = false; }
        }
        if (e.time == e.shown) return;  // the entities and the camera can be moved now, for another key
        e.shown = e.time;
        e.stageHand.pose(m_scene, e.time);
        if (!e.through || e.sequence.keys.empty()) return;
        const story::CinematicSample s = e.sequence.sample(e.time);
        EditorCamera& c = m_viewports[0].camera;
        c.position   = s.position;
        c.yaw        = s.yaw;
        c.pitch      = s.pitch;
        c.fovDegrees = s.fovDegrees;
    }

    // ---- the panel -------------------------------------------------------------------------------------------------------
    void EditorApp::drawStoryPanel(const Rect&)
    {
        if (!m_storyEdit) m_storyEdit = std::make_shared<StoryEdit>();
        StoryEdit& e = *m_storyEdit;
        const f32 s = m_ui.style().scale;
        const Rect all = m_ui.contentRegion();
        const f32 listW = 210.0f * s;
        m_ui.beginPanel("##stories", { all.x, all.y, listW, all.h }, true, rgba(24, 25, 29));
        for (const bool quest : { true, false })
        {
            m_ui.textDim(quest ? "Quests" : "Cutscenes");
            for (const u64 id : std::vector<u64>(m_assets->scripts()))
            {
                const std::string path = m_assets->pathOf(id);
                if (!path.ends_with(quest ? story::kQuestExtension : story::kSequenceExtension) || path.starts_with("selftest://")) continue;
                const auto f = e.files.find(path);
                const bool chosen = m_ui.selectable(std::filesystem::path(path).stem().string() + (f != e.files.end() && f->second.dirty ? " *" : "") + "##" + path, e.open == path);
                m_ui.tooltip(path);
                if (chosen) openStory(id);
            }
            if (m_ui.button(quest ? "New Quest" : "New Cutscene", { m_ui.availableWidth(), 0 })) createStory(quest);
            m_ui.spacing();
        }
        m_ui.endPanel();
        const Rect rest{ all.x + listW + 6.0f * s, all.y, all.w - listW - 6.0f * s, all.h };
        m_ui.beginPanel("##story", rest, false, 0);
        if (e.open.empty()) m_ui.textWrapped("Quests, conversations and cutscenes. A quest is a text file with stages and goals over the facts of the game; a cutscene moves the camera and entities along a timeline. Conversations are written in scripts and logic graphs with 'say' and 'choice'.", m_ui.style().textDim);
        else if (e.now()) drawCutsceneEditor(e, rest);
        else drawQuestView(e, rest);
        m_ui.endPanel();
    }

    // ---- quests ----------------------------------------------------------------------------------------------------------
    void EditorApp::drawQuestView(StoryEdit& e, const Rect&)
    {
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale;
        const content::ScriptAsset* asset = m_assets->script(m_assets->resolve(e.open, reflect::AssetKind::Script));
        if (!asset) { e.open.clear(); return; }
        std::string error;
        const auto quest = story::readQuest(asset->source, asset->path, error);
        story::StorySystem& told = m_game->story();
        const story::StorySystem::QuestView* live = m_playing ? told.quest(asset->path) : nullptr;
        const u32 nowAt = live && live->stage != kInvalidIndex && quest && live->stage < quest->stages.size() ? live->stage : kInvalidIndex;

        if (m_ui.button("Open Text##quest")) openTextFile(asset->path);
        m_ui.tooltip("In the program Windows has for it. The picture here follows when the file is saved, also while playing.");
        m_ui.sameLine(6);
        if (m_playing && quest)
        {
            if (nowAt == kInvalidIndex) { if (m_ui.button("Begin Quest")) (void)told.beginQuest(quest->name); }
            else if (const u32 to = quest->find(e.stage); to != kInvalidIndex && to != nowAt) { if (m_ui.button("Go to This Stage")) (void)told.setQuest(quest->name, e.stage); }
            m_ui.sameLine(12);
        }
        if (!quest) { m_ui.text(error, rgba(255, 110, 90)); return; }
        m_ui.textf("{}   {}{}", quest->title, quest->starts.code ? "begins when " + quest->starts.text : std::format("begins with beginQuest(\"{}\")", quest->name), quest->repeats ? ", repeats" : "");

        const Rect all = m_ui.contentRegion();
        const f32 sideW = (std::min)(all.w * 0.42f, 420.0f * s);
        const Rect graph{ all.x, all.y, all.w - sideW - 6.0f * s, all.h }, side{ graph.right() + 6.0f * s, all.y, sideW, all.h };
        ui::DrawList& dl = m_ui.draw();
        dl.rectFilled(graph, rgba(20, 21, 24));
        dl.pushClip(graph);
        // In the order of the file, from the left to the right and then the next line; the ends that nobody wrote come last.
        const f32 boxW = 158.0f * s, boxH = 46.0f * s, gapX = 46.0f * s, gapY = 40.0f * s;
        const u32 columns = (std::max)(1u, static_cast<u32>((graph.w - 20.0f * s + gapX) / (boxW + gapX)));
        const auto boxOf = [&](u32 i) { return Rect{ graph.x + 14.0f * s + static_cast<f32>(i % columns) * (boxW + gapX), graph.y + 14.0f * s + static_cast<f32>(i / columns) * (boxH + gapY), boxW, boxH }; };
        const auto way = [&](u32 from, u32 to, u32 color, f32 shift) {
            const Rect a = boxOf(from), b = boxOf(to);
            Vec2 p{ a.right(), a.y + a.h * 0.5f + shift }, q{ b.x, b.y + b.h * 0.5f + shift };
            if (from / columns != to / columns || to != from + 1)  // around: below one, into the other from below or above
            {
                const bool down = b.y > a.y;
                p = { a.x + a.w * 0.5f + shift * 3.0f, a.bottom() };
                q = { b.x + b.w * 0.5f + shift * 3.0f, down ? b.y : b.bottom() };
                const f32 mid = a.bottom() + gapY * 0.5f + shift;
                dl.line(p, { p.x, mid }, color, 1.5f * s);
                dl.line({ p.x, mid }, { q.x, mid }, color, 1.5f * s);
                dl.line({ q.x, mid }, q, color, 1.5f * s);
                const f32 y = down ? -6.0f * s : 6.0f * s;
                dl.triangle(q, { q.x - 4.0f * s, q.y + y }, { q.x + 4.0f * s, q.y + y }, color);
                return;
            }
            dl.line(p, q, color, 1.5f * s);
            dl.triangle(q, { q.x - 6.0f * s, q.y - 4.0f * s }, { q.x - 6.0f * s, q.y + 4.0f * s }, color);
        };
        for (u32 i = 0; i < quest->stages.size(); ++i)
        {
            const story::Stage& stage = quest->stages[i];
            if (stage.next != kInvalidIndex) way(i, stage.next, rgba(150, 155, 165), 0.0f);
            for (usize w = 0; w < stage.ways.size(); ++w) way(i, stage.ways[w].to, rgba(232, 128, 36, 190), static_cast<f32>(w + 1) * 5.0f * s);
        }
        for (u32 i = 0; i < quest->stages.size(); ++i)
        {
            const story::Stage& stage = quest->stages[i];
            const Rect b = boxOf(i);
            const bool chosen = e.stage == stage.name;
            dl.roundedFilled(b, 5.0f * s, i == nowAt ? rgba(120, 66, 20) : stage.ends() ? rgba(38, 52, 44) : rgba(44, 46, 54));
            dl.roundedRect(b, 5.0f * s, chosen ? st.accent : rgba(80, 84, 94), chosen ? 2.0f * s : 1.0f);
            m_ui.drawText(dl, { b.x + 8.0f * s, b.y + 4.0f * s }, stage.name, rgba(240, 240, 244), b.right() - 4.0f * s);
            std::string below = stage.text;
            if (i == nowAt && live) { u32 done = 0; for (const auto& g : live->goals) done += g.reached; if (!live->goals.empty()) below = std::format("{} of {} goals", done, live->goals.size()); }
            else if (below.empty()) below = stage.goals.empty() ? "" : std::format("{} goal{}", stage.goals.size(), stage.goals.size() == 1 ? "" : "s");
            m_ui.drawText(dl, { b.x + 8.0f * s, b.y + 23.0f * s }, below, st.textDim, b.right() - 4.0f * s);
            m_ui.mark("stage:" + stage.name, b);
            if (m_ui.isHovering(b.intersect(graph)) && m_ui.input().mousePressed[0]) e.stage = stage.name;
        }
        dl.popClip();

        m_ui.beginPanel("##questSide", side, true, rgba(24, 25, 29));
        const u32 at = quest->find(e.stage) != kInvalidIndex ? quest->find(e.stage) : nowAt != kInvalidIndex ? nowAt : 0;
        const story::Stage& stage = quest->stages[at];
        m_ui.heading(stage.name);
        if (!stage.text.empty()) m_ui.textWrapped(stage.text);
        for (usize g = 0; g < stage.goals.size(); ++g)
        {
            const story::Goal& goal = stage.goals[g];
            std::string state;
            if (at == nowAt && live && g < live->goals.size()) state = goal.of > 0.0 ? std::format("  {:g} of {:g}", live->goals[g].number, goal.of) : live->goals[g].reached ? "  reached" : "  not yet";
            m_ui.text(std::format("{}{}{}", goal.optional ? "(optional) " : "", goal.text, state), state == "  reached" || (at == nowAt && live && g < live->goals.size() && live->goals[g].reached) ? rgba(130, 205, 120) : 0);
            m_ui.textWrapped(goal.of > 0.0 ? std::format("    count {} of {:g}", goal.when.text, goal.of) : "    when " + goal.when.text, st.textDim);
        }
        for (const story::Stage::Way& w : stage.ways) m_ui.textWrapped(std::format("if {} -> {}", w.when.text, quest->stages[w.to].name), rgba(232, 128, 36));
        for (const story::Stage::Effect& x : stage.sets) m_ui.textWrapped(std::format("sets {} = {}", x.fact, x.value.text));
        if (stage.next != kInvalidIndex) m_ui.textDim("then " + quest->stages[stage.next].name);
        else if (!stage.ends()) m_ui.textDim("waits for a way or for setQuest()");
        m_ui.endPanel();
    }

    // ---- cutscenes -------------------------------------------------------------------------------------------------------
    void EditorApp::drawCutsceneEditor(StoryEdit& e, const Rect&)
    {
        StoryEdit::File& f = *e.now();
        const ui::Style& st = m_ui.style();
        const platform::InputState& in = m_window->input();
        const f32 s = st.scale;
        if (!f.error.empty())
        {
            m_ui.text(f.error, rgba(255, 110, 90));
            if (m_ui.button("Open Text##cut")) openTextFile(e.open);
            return;
        }
        if (in.mousePressed[0] || in.mousePressed[1]) e.hasKeys = false;
        if (!in.mouseDown[0]) f.kept = false;
        const f32 duration = (std::max)(f.doc["duration"].asFloat(60.0f), 0.1f);
        e.time = std::clamp(e.time, 0.0f, duration);
        const auto add = [&](const std::string& list, JsonValue item) {
            f.keep();
            JsonValue::Array& a = arrayOf(at(f.doc, list));
            // A second key at the same time takes the place of the first, and keeps what was set on it.
            const f32 t = item["t"].asFloat();
            const bool curve = list == "keys" || list == "fade" || list.ends_with("/move") || list.ends_with("/keys");
            const auto same = std::find_if(a.begin(), a.end(), [&](const JsonValue& k) { return curve && std::abs(k["t"].asFloat() - t) < 0.02f; });
            e.row = list;
            if (same != a.end()) { for (const auto& [k, v] : item.asObject()) objectOf(*same)[k] = v; e.key = static_cast<i32>(same - a.begin()); }
            else { a.push_back(std::move(item)); e.key = static_cast<i32>(a.size()) - 1; }
            e.touched(f); };
        const EntityId who = m_scene.isValid(m_selected) ? m_selected : ecs::kNullEntity;
        const std::string whoName = who != ecs::kNullEntity ? m_scene.name(who) : std::string();
        const auto trackOf = [&](const std::string& entity) {
            JsonValue::Array& tracks = arrayOf(at(f.doc, "tracks"));
            usize i = 0;
            while (i < tracks.size() && tracks[i]["entity"].asString() != entity) ++i;
            if (i == tracks.size()) tracks.push_back(JsonValue(JsonValue::Object{ { "entity", entity } }));
            return std::format("tracks/{}", i); };

        // ---- tools ----
        if (m_ui.iconButton("##cutPlay", e.running ? ui::Icon::Pause : ui::Icon::Play, e.running, "Space: runs through it in the viewport. Sounds, lines and animations only play in the game.")) { e.running = !e.running; if (e.running && e.time >= duration) e.time = 0.0f; e.preview = true; }
        m_ui.sameLine(4);
        if (m_ui.button("In the Game##cut") && !m_playing)
        {
            if (content::ScriptAsset* a = m_assets->script(f.id)) a->source = f.text();
            const std::string path = e.open;
            play();
            e.playNext = path;
        }
        m_ui.tooltip("Starts the game and plays it there, with everything. Esc stops.");
        m_ui.sameLine(12);
        if (m_ui.button("Save##cut")) saveStories();
        m_ui.sameLine(4);
        if (m_ui.button("Undo##cut")) e.step(f, false);
        m_ui.sameLine(4);
        if (m_ui.button("Redo##cut")) e.step(f, true);
        m_ui.sameLine(12);
        if (m_ui.button("Key Camera")) add("keys", cameraKey(e.time));
        m_ui.tooltip("C: the view of the viewport becomes the camera at this time.");
        m_ui.sameLine(4);
        const auto keyEntity = [&] {
            if (who == ecs::kNullEntity) { notify("Select an entity first"); return; }
            f.keep();
            const world::TransformComponent& t = m_scene.transform(who);
            JsonValue::Object k{ { "t", rounded(e.time) }, { "pos", threeOf(t.position.toFloat()) }, { "rot", threeOf(t.rotation.toEulerDegrees()) } };
            if ((t.scale - Vec3{ 1, 1, 1 }).lengthSq() > 1e-6f) k["scale"] = threeOf(t.scale);
            add(trackOf(whoName) + "/move", JsonValue(std::move(k)));
        };
        if (m_ui.button("Key Entity")) keyEntity();
        m_ui.tooltip("K: where the selected entity stands now becomes its place at this time.");
        m_ui.sameLine(4);
        if (m_ui.button("Add...##cut")) m_ui.openPopup("##addCut");
        if (m_ui.beginPopup("##addCut", 250.0f * s))
        {
            const JsonValue t = rounded(e.time);
            if (m_ui.menuItem("Line")) add("lines", JsonValue(JsonValue::Object{ { "t", t }, { "seconds", 3 }, { "who", whoName }, { "text", "..." } }));
            if (m_ui.menuItem("Sound")) add("sounds", JsonValue(JsonValue::Object{ { "t", t }, { "sound", "builtin://audio/chime" }, { "at", whoName } }));
            if (m_ui.menuItem("Message")) add("messages", JsonValue(JsonValue::Object{ { "t", t }, { "to", whoName }, { "message", "activate" }, { "value", true } }));
            if (m_ui.menuItem("Fade")) add("fade", JsonValue(JsonValue::Object{ { "t", t }, { "value", 1 } }));
            if (who != ecs::kNullEntity)
            {
                m_ui.separator();
                m_ui.textDim(whoName);
                if (m_ui.menuItem("Animation")) { f.keep(); add(trackOf(whoName) + "/clips", JsonValue(JsonValue::Object{ { "t", t }, { "clip", "" } })); }
                for (const story::MovableField& field : story::movableFields(m_scene, who))
                {
                    if (!m_ui.menuItem(field.path)) continue;
                    f.keep();
                    const std::string track = trackOf(whoName);
                    JsonValue::Array& fields = arrayOf(at(f.doc, track + "/fields"));
                    usize i = 0;
                    while (i < fields.size() && fields[i]["field"].asString() != field.path) ++i;
                    if (i == fields.size()) fields.push_back(JsonValue(JsonValue::Object{ { "field", field.path } }));
                    add(std::format("{}/fields/{}/keys", track, i), JsonValue(JsonValue::Object{ { "t", t }, { "value", field.count == 1 ? rounded(field.value[0]) : threeOf({ field.value[0], field.value[1], field.value[2] }) } }));
                }
            }
            else m_ui.textDim("Select an entity to animate it");
            m_ui.endPopup();
        }
        m_ui.sameLine(12);
        if (m_ui.button(e.preview ? "Preview On" : "Preview Off")) { e.preview = !e.preview; e.shown = -1.0f; }
        m_ui.tooltip("The entities stand where the cutscene has them. The scene itself is not changed.");
        m_ui.sameLine(4);
        if (m_ui.button(e.through ? "Free View" : "Its Camera")) { e.through = !e.through; e.shown = -1.0f; }
        m_ui.tooltip("Its Camera: the viewport looks through the camera of the cutscene. It can still be moved, for Key Camera.");
        m_ui.sameLine(12);
        if (m_ui.button("Fit##cut")) e.fit = true;
        m_ui.sameLine(4);
        const bool closing = m_ui.button(f.askClose ? "Close without Saving##cut" : "Close##cut");
        if (closing && f.dirty && !f.askClose) { f.askClose = true; notify("It has changes that are not saved"); }
        else if (closing) { dropCutPreview(); const std::string path = std::exchange(e.open, {}); e.files.erase(path); return; }

        // ---- rows ----
        std::vector<Row> rows{ { "Camera", "keys", 'k' } };
        for (usize i = 0; i < f.doc["tracks"].size(); ++i)
        {
            const JsonValue& t = f.doc["tracks"][i];
            const std::string name = t["entity"].asString(), path = std::format("tracks/{}", i);
            if (t["move"].size()) rows.push_back({ name, path + "/move", 'm' });
            for (usize k = 0; k < t["fields"].size(); ++k) rows.push_back({ name + "  " + t["fields"][k]["field"].asString(), std::format("{}/fields/{}/keys", path, k), 'f' });
            if (t["clips"].size()) rows.push_back({ name + "  animations", path + "/clips", 'c' });
        }
        if (f.doc["lines"].size()) rows.push_back({ "Lines", "lines", 'l' });
        if (f.doc["sounds"].size()) rows.push_back({ "Sounds", "sounds", 's' });
        if (f.doc["messages"].size()) rows.push_back({ "Messages", "messages", 'g' });
        if (f.doc["fade"].size()) rows.push_back({ "Fade", "fade", 'd' });

        const Rect all = m_ui.contentRegion();
        const f32 sideW = (std::min)(all.w * 0.34f, 330.0f * s), nameW = 170.0f * s, rowH = 22.0f * s;
        const Rect area{ all.x, all.y, all.w - sideW - 6.0f * s, all.h }, side{ area.right() + 6.0f * s, all.y, sideW, all.h };
        const Rect ruler{ area.x + nameW, area.y, area.w - nameW, rowH }, tracks{ ruler.x, ruler.bottom(), ruler.w, area.h - rowH };
        const f32 margin = 12.0f * s;
        if (e.fit) { e.pixels = (ruler.w - 2.0f * margin) / duration; e.first = 0.0f; e.fit = false; }
        const auto xOf = [&](f32 t) { return ruler.x + margin + (t - e.first) * e.pixels; };
        const auto timeAt = [&](f32 x) { return e.first + (x - ruler.x - margin) / e.pixels; };
        const Vec2 mouse{ in.mouseX, in.mouseY };
        if (m_ui.isHovering(area) && in.wheel != 0.0f)
        {
            const f32 held = timeAt(mouse.x);
            e.pixels = std::clamp(e.pixels * std::pow(1.2f, in.wheel), 2.0f, 2000.0f);
            e.first = (std::max)(0.0f, held - (mouse.x - ruler.x - margin) / e.pixels);
        }
        if (m_ui.isHovering(ruler) && in.mousePressed[0]) { e.dragTime = e.hasKeys = true; e.running = false; }
        if (!in.mouseDown[0]) e.dragTime = e.dragKey = false;
        const auto snapped = [&](f32 t) { return in.shift ? std::clamp(t, 0.0f, duration) : std::clamp(std::round(t * 20.0f) / 20.0f, 0.0f, duration); };
        if (e.dragTime) { e.time = snapped(timeAt(mouse.x)); e.preview = true; }

        ui::DrawList& dl = m_ui.draw();
        dl.rectFilled(area, rgba(20, 21, 24));
        dl.rectFilled(ruler, rgba(34, 36, 42));
        dl.pushClip(ruler);
        const f32 step = rulerStep(e.pixels, 52.0f * s);
        for (f32 t = std::floor(e.first / step) * step; t <= duration + 0.001f && xOf(t) < ruler.right(); t += step)
        {
            dl.line({ xOf(t), ruler.bottom() - 6.0f * s }, { xOf(t), ruler.bottom() }, st.textDim);
            m_ui.drawText(dl, { xOf(t) + 3.0f * s, ruler.y + 2.0f * s }, step < 1.0f ? std::format("{:.1f}", t) : std::format("{:.0f}", t), st.textDim);
        }
        dl.popClip();
        for (f32 t = 0.0f; t <= duration; t += 0.5f) m_ui.mark(std::format("time:{:g}", t), { xOf(t) - 1, ruler.y + ruler.h * 0.5f, 2, 2 });
        m_ui.drawText(dl, { area.x + 6.0f * s, ruler.y + 2.0f * s }, std::format("{:.2f} s", e.time), st.textDim);

        if (in.mousePressed[0] && m_ui.isHovering(tracks)) { e.hasKeys = true; e.key = -1; }
        for (usize r = 0; r < rows.size(); ++r)
        {
            const Row& row = rows[r];
            const f32 y = tracks.y + static_cast<f32>(r) * rowH;
            if (y + rowH > area.bottom()) break;
            if (r % 2) dl.rectFilled({ area.x, y, area.w, rowH }, rgba(27, 28, 32));
            m_ui.drawText(dl, { area.x + 6.0f * s, y + 2.0f * s }, row.label, row.list == e.row ? rgba(255, 255, 255) : st.text, ruler.x - 4.0f * s);
            dl.pushClip({ tracks.x, y, tracks.w, rowH });
            const JsonValue& keys = at(f.doc, row.list);
            const u32 color = colorOf(row.kind);
            for (usize k = 0; k < keys.size(); ++k)
            {
                const f32 t = keys[k]["t"].asFloat(), x = xOf(t), cy = y + rowH * 0.5f;
                const bool chosen = e.row == row.list && e.key == static_cast<i32>(k);
                Rect hit{ x - 6.0f * s, y, 12.0f * s, rowH };
                if (row.kind == 'l')
                {
                    hit = { x, y + 2.0f * s, (std::max)(keys[k]["seconds"].asFloat(3.0f) * e.pixels, 8.0f * s), rowH - 4.0f * s };
                    dl.roundedFilled(hit, 3.0f * s, chosen ? rgba(150, 82, 26) : rgba(62, 66, 78));
                    m_ui.drawText(dl, { hit.x + 5.0f * s, hit.y }, keys[k]["text"].asString(), rgba(230, 230, 236), hit.right() - 3.0f * s);
                }
                else
                {
                    const f32 d = (chosen ? 6.5f : 5.0f) * s;
                    if (row.kind == 'k' && keys[k]["cut"].asBool()) dl.line({ x, y }, { x, y + rowH }, color, 2.0f * s);
                    dl.triangle({ x - d, cy }, { x, cy - d }, { x + d, cy }, chosen ? rgba(255, 255, 255) : color);
                    dl.triangle({ x - d, cy }, { x + d, cy }, { x, cy + d }, chosen ? rgba(255, 255, 255) : color);
                }
                m_ui.mark(std::format("key:{}:{}", row.list, k), { x, y, 2.0f, rowH });
                if (in.mousePressed[0] && m_ui.isHovering(hit.intersect(tracks))) { e.row = row.list; e.key = static_cast<i32>(k); e.dragKey = true; e.grab = timeAt(mouse.x) - t; }
            }
            dl.popClip();
        }
        if (e.dragKey && e.key >= 0)
            if (JsonValue::Array& keys = arrayOf(at(f.doc, e.row)); e.key < static_cast<i32>(keys.size()))
            {
                const f32 t = snapped(timeAt(mouse.x) - e.grab), was = keys[static_cast<usize>(e.key)]["t"].asFloat();
                if (std::abs(t - was) > 1e-4f && std::abs(timeAt(mouse.x) - e.grab - was) * e.pixels > 3.0f) { f.keep(); objectOf(keys[static_cast<usize>(e.key)])["t"] = rounded(t); e.touched(f); }
            }
        dl.pushClip({ ruler.x, area.y, ruler.w, area.h });
        dl.rectFilled({ xOf(duration), tracks.y, (std::max)(0.0f, area.right() - xOf(duration)), tracks.h }, rgba(0, 0, 0, 90));
        dl.line({ xOf(e.time), ruler.y }, { xOf(e.time), area.bottom() }, st.accent, 2.0f);
        dl.popClip();
        dl.line({ ruler.x, area.y }, { ruler.x, area.bottom() }, st.border);

        // ---- the selected key, or the whole ----
        m_ui.beginPanel("##cutSide", side, true, rgba(24, 25, 29));
        for (const std::string& p : e.problems) m_ui.textWrapped(p, rgba(255, 150, 90));
        const auto number = [&](JsonValue::Object& o, const char* key, const char* label, f32 usual, f32 speed, f32 lo, f32 hi, const char* tip) {
            f32 v = o.contains(key) ? o[key].asFloat(usual) : usual;
            m_ui.propertyLabel(label);
            if (*tip) m_ui.tooltip(tip);
            if (m_ui.dragFloat(std::format("##{}", key), v, speed, lo, hi, "{:.2f}")) { f.keep(); o[key] = rounded(v); e.touched(f); } };
        const auto yes = [&](JsonValue::Object& o, const char* key, const char* label, bool usual, const char* tip) {
            bool v = o.contains(key) ? o[key].asBool(usual) : usual;
            if (m_ui.checkbox(label, v)) { f.keep(); o[key] = v; e.touched(f); }
            if (*tip) m_ui.tooltip(tip); };
        const char kind = [&] { for (const Row& r : rows) if (r.list == e.row) return r.kind; return '\0'; }();
        JsonValue::Array* keys = kind && e.key >= 0 ? &arrayOf(at(f.doc, e.row)) : nullptr;
        if (keys && e.key < static_cast<i32>(keys->size()))
        {
            JsonValue::Object& o = objectOf((*keys)[static_cast<usize>(e.key)]);
            number(o, "t", "Time", 0, 0.01f, 0, 36000, "Seconds");
            for (const Part& p : kParts)
            {
                if (p.row != kind) continue;
                char type = p.type;
                if (type == 'x') type = o[p.key].isArray() ? 'v' : o[p.key].isBool() ? 'b' : o[p.key].isString() ? 's' : 'n';
                if (type == 'n') number(o, p.key, p.label, p.usual, p.speed > 0.0f ? p.speed : 0.02f, p.lo, p.hi, p.tip);
                else if (type == 'b') yes(o, p.key, p.label, p.usual != 0.0f, p.tip);
                else if (type == 'v')
                {
                    const JsonValue now = o.contains(p.key) ? o[p.key] : threeOf({ p.usual, p.usual, p.usual });
                    Vec3 v{ now[usize{ 0 }].asFloat(), now[usize{ 1 }].asFloat(), now[usize{ 2 }].asFloat() };
                    m_ui.propertyLabel(p.label);
                    if (*p.tip) m_ui.tooltip(p.tip);
                    if (m_ui.dragFloat3(std::format("##{}", p.key), v, p.speed)) { f.keep(); o[p.key] = threeOf(v); e.touched(f); }
                }
                else
                {
                    std::string text = o[p.key].asString();
                    std::vector<std::string> choices;
                    if (type == 'e') m_scene.registry().each<world::NameComponent>([&](EntityId, const world::NameComponent& n) { choices.push_back(n.name); });
                    else if (type == 'a') { for (const u64 id : m_assets->sounds()) if (m_assets->sound(id)->sound) choices.push_back(m_assets->pathOf(id)); for (const u64 id : m_assets->audioClips()) choices.push_back(m_assets->pathOf(id)); }
                    else if (type == 'c') for (const u64 id : m_assets->animClips()) choices.push_back(m_assets->pathOf(id));
                    m_ui.propertyLabel(p.label);
                    if (*p.tip) m_ui.tooltip(p.tip);
                    bool changed = false;
                    if (!choices.empty()) { std::sort(choices.begin(), choices.end()); changed = pickText(p.key, choices, text); m_ui.sameLine(4); }
                    if (m_ui.inputText(std::format("##{}", p.key), text, true) || changed) { f.keep(); o[p.key] = text; e.touched(f); }
                }
            }
            if (m_ui.button("Go There##cut")) { e.time = std::clamp(o["t"].asFloat(), 0.0f, duration); e.preview = true; }
            m_ui.sameLine(4);
            if (m_ui.button("Delete Key")) removeCutKey();
        }
        else
        {
            m_ui.heading("Cutscene");
            JsonValue::Object& o = objectOf(f.doc);
            number(o, "duration", "Duration", 60, 0.02f, 0.1f, 36000, "Seconds");
            number(o, "blendIn", "Glide In", 0, 0.01f, 0, 60, "Seconds from the player's view to the first key; 0: a cut");
            number(o, "blendOut", "Glide Out", 0, 0.01f, 0, 60, "Seconds back to the player's view");
            yes(o, "skip", "Can Be Skipped", true, "Skipped or watched: afterwards everything is in the same place");
            m_ui.textWrapped(std::format("playCutscene(\"{}\") in a script or graph starts it.", std::filesystem::path(e.open).parent_path().generic_string() == "Content/Stories" ? std::filesystem::path(e.open).stem().string() : e.open), st.textDim);
        }
        m_ui.endPanel();

        // ---- keys ----
        if (!e.hasKeys || m_ui.wantsKeyboard() || m_flying) return;
        if (in.ctrl && in.pressed('S')) saveStories();
        else if (in.ctrl && in.pressed('Z')) e.step(f, in.shift);
        else if (in.ctrl && in.pressed('Y')) e.step(f, true);
        else if (in.pressed(VK_DELETE)) removeCutKey();
        else if (in.pressed(VK_SPACE)) { e.running = !e.running; if (e.running && e.time >= duration) e.time = 0.0f; }
        else if (in.pressed('C') && !in.ctrl) add("keys", cameraKey(e.time));
        else if (in.pressed('K') && !in.ctrl) keyEntity();
    }

    void EditorApp::removeCutKey()
    {
        StoryEdit& e = *m_storyEdit;
        StoryEdit::File* f = e.now();
        if (!f || e.key < 0) return;
        JsonValue::Array& keys = arrayOf(at(f->doc, e.row));
        if (e.key >= static_cast<i32>(keys.size())) return;
        f->keep();
        keys.erase(keys.begin() + e.key);
        // A field without keys, and an entity nothing happens to, go too.
        if (e.row.starts_with("tracks/"))
        {
            JsonValue::Array& tracks = arrayOf(at(f->doc, "tracks"));
            for (JsonValue& t : tracks)
                if (t["fields"].size()) std::erase_if(arrayOf(objectOf(t)["fields"]), [](const JsonValue& x) { return x["keys"].size() == 0; });
            std::erase_if(tracks, [](const JsonValue& t) { return t["move"].size() + t["fields"].size() + t["clips"].size() == 0; });
        }
        e.key = -1;
        e.touched(*f);
    }
}
