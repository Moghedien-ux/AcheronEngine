// The "Sound" tab (T25.6): sounds made of files, music made of states, and the mixer. What is changed is heard at once.
// Docs/Gameplay/Phase25.md, section T25.6.
#include "EditorApp.h"
#include "GraphCanvas.h"
#include <Acheron/Audio/Clip.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numbers>

namespace acheron::editor
{
    using ui::Rect;
    using ui::rgba;
    using namespace audio;

    namespace
    {
        constexpr const char* kFolder = "Content/Audio/";
        constexpr u32 kDark = rgba(24, 25, 29), kRed = rgba(245, 115, 95);

        struct Doc { Sound sound; Music music; MixDocument mix; };
        enum class Kind { Sound, Music, Mix };
        Kind kindOf(const std::string& path) { return path.ends_with(kMusicExtension) ? Kind::Music : path.ends_with(kMixExtension) ? Kind::Mix : Kind::Sound; }
        std::string write(Kind k, const Doc& d) { return k == Kind::Sound ? writeSound(d.sound) : k == Kind::Music ? writeMusic(d.music) : writeMix(d.mix); }
        bool read(Kind k, const std::string& text, Doc& d, std::string& error)
        {
            const auto put = [](auto v, auto& to) { if (!v) return false; to = std::move(*v); return true; };
            return k == Kind::Sound ? put(readSound(text, error), d.sound) : k == Kind::Music ? put(readMusic(text, error), d.music) : put(readMix(text, error), d.mix);
        }
        std::string free(std::string want, const auto& taken) { std::string n = want; for (u32 i = 2; taken(n); ++i) n = std::format("{} {}", want, i); return n; }
    }

    struct EditorApp::SoundEdit
    {
        struct File
        {
            Kind kind{ Kind::Sound };
            Doc doc;
            std::string text, saved, error;
            std::vector<std::string> undo, redo;
            bool kept{ false };
        };
        std::map<u64, File> files;
        u64 open{ 0 };
        bool hasKeys{ false };
        u64 playing{ 0 };
        f32 distance{ 3.0f };
        std::map<std::string, std::string> words;  // of the preview
        std::map<std::string, f32> numbers;
        const void* curve{ nullptr };
        i32 point{ -1 };
        bool drag{ false };
        std::array<f32, kMixBuses> meter{};
        std::set<std::string> snapshots;           // that are tried out
        [[nodiscard]] File* now() { const auto it = files.find(open); return it == files.end() ? nullptr : &it->second; }
    };

    bool EditorApp::soundHasKeys() const { return m_bottomTab == kSoundTab && m_soundEdit && m_soundEdit->hasKeys; }

    void EditorApp::openSound(u64 id)
    {
        const content::SoundAsset* a = m_assets->sound(id);
        if (!a) return;
        if (!m_soundEdit) m_soundEdit = std::make_shared<SoundEdit>();
        m_bottomTab = kSoundTab;
        m_soundEdit->open = id;
        m_soundEdit->curve = nullptr;
        if (m_soundEdit->files.contains(id)) return;
        SoundEdit::File& f = m_soundEdit->files[id];
        f.kind = kindOf(a->path);
        (void)read(f.kind, a->json, f.doc, f.error);
        f.text = f.saved = write(f.kind, f.doc);
    }

    void EditorApp::openMixer()
    {
        const u64 id = m_assets->addSound(kProjectMix, {});
        std::string error;
        if (!m_assets->sound(id)->mix) (void)updateSoundAsset(*m_assets, id, writeMix(standardMix()), error);
        openSound(id);
    }

    void EditorApp::createSound(bool music, const std::vector<std::string>& files)
    {
        const std::filesystem::path folder = std::filesystem::path(m_assets->contentRoot()) / kFolder;
        const std::string end(music ? kMusicExtension : kSoundExtension);
        std::error_code ec;
        std::string name = free(files.empty() ? (music ? "Music" : "Sound") : std::filesystem::path(files[0]).stem().string(), [&](const std::string& n) { return std::filesystem::exists(folder / (n + end), ec); });
        Doc d;
        if (music) { d.music.states.push_back({ "Calm" }); for (const std::string& f : files) d.music.states[0].tracks.push_back({ f }); }
        else { d.sound.layers.push_back({}); d.sound.layers[0].cases.emplace_back(); for (const std::string& f : files) d.sound.layers[0].cases[0].files.push_back({ f }); }
        std::filesystem::create_directories(folder, ec);
        const std::string path = kFolder + name + end;
        if (!graphWriteFileAtomic((folder / (name + end)).string(), write(music ? Kind::Music : Kind::Sound, d))) { notify(std::format("Cannot write {}", path)); return; }
        if (const u64 id = loadSoundFile(*m_assets, path)) openSound(id);
    }

    // Copies a file to Content/Audio, unless it lies in the project already. Its path there, or "".
    std::string EditorApp::importSoundFile(const std::string& file)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path root = fs::weakly_canonical(m_assets->contentRoot(), ec), from = fs::weakly_canonical(file, ec);
        std::string path = from.lexically_relative(root).generic_string();
        if (path.empty() || path.starts_with(".."))
        {
            fs::create_directories(root / kFolder, ec);
            std::string name = free(from.stem().string(), [&](const std::string& n) { return fs::exists(root / kFolder / (n + from.extension().string()), ec); });
            path = kFolder + name + from.extension().string();
            if (!fs::copy_file(from, root / path, ec)) { notify(std::format("Cannot copy {}", file)); return {}; }
        }
        std::string error;
        if (!loadSoundClip(*m_assets, path, &error)) { notify(std::format("{}: {}", path, error)); return {}; }
        return path;
    }

    void EditorApp::saveSounds()
    {
        if (!m_soundEdit) return;
        for (auto& [id, f] : m_soundEdit->files)
        {
            if (f.text == f.saved || !f.error.empty()) continue;
            const std::filesystem::path path = std::filesystem::path(m_assets->contentRoot()) / m_assets->pathOf(id);
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            if (!graphWriteFileAtomic(path.string(), f.text)) { notify(std::format("Cannot write {}", m_assets->pathOf(id))); continue; }
            f.saved = f.text;
            notify(std::format("Saved {}", m_assets->pathOf(id)));
        }
    }

    ecs::EntityId EditorApp::placeSound(u64 id, const DVec3& at)
    {
        beginEdit("Place Sound");
        const ecs::EntityId e = m_scene.createEntity(m_assets->nameOf(id));
        m_scene.transform(e).position = at;
        const content::SoundAsset* a = m_assets->sound(id);
        if (a && a->music)
        {
            auto& z = m_scene.registry().emplace<world::SoundZoneComponent>(e);
            z.music.id = id;
            z.shape = world::ZoneShape::Everywhere;
            z.reverb = world::ZoneReverb::Keep;
        }
        else if (a) m_scene.registry().emplace<world::AudioSourceComponent>(e).sound.id = id;
        else m_scene.registry().emplace<world::AudioSourceComponent>(e).clip.id = id;
        m_scene.updateTransforms();
        select(e);
        return e;
    }

    // One file of a project: chosen from a list, or brought in from outside.
    bool EditorApp::drawSoundFile(const std::string& label, std::string& path)
    {
        reflect::AssetRef ref{ path.empty() ? 0 : content::AssetDatabase::idFromPath(path) };
        if (!drawAssetPicker(label, ref, reflect::AssetKind::Audio)) return false;
        path = ref.id ? m_assets->pathOf(ref.id) : std::string();
        return true;
    }

    bool EditorApp::drawSoundCurve(SoundCurve& c)
    {
        SoundEdit& e = *m_soundEdit;
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale;
        const platform::InputState& in = m_window->input();
        const bool hz = c.to == CurveTarget::Cutoff;
        const f32 low = c.to == CurveTarget::Volume ? -40.0f : hz ? 100.0f : -24.0f, high = c.to == CurveTarget::Volume ? 12.0f : hz ? 20000.0f : 24.0f;
        const f32 end = c.points.empty() ? 1.0f : (std::max)(c.points.back().x * 1.15f, 0.1f);
        const Rect r = m_ui.allocate(m_ui.availableWidth(), 62.0f * s);
        m_ui.mark(c.by + " curve", r);
        ui::DrawList& dl = m_ui.draw();
        const auto xOf = [&](f32 x) { return r.x + 4 + x / end * (r.w - 8); };
        const auto part = [&](f32 y) { return hz ? std::log((std::max)(y, low) / low) / std::log(high / low) : (y - low) / (high - low); };
        const auto yOf = [&](f32 y) { return r.bottom() - 4 - std::clamp(part(y), 0.0f, 1.0f) * (r.h - 8); };
        const auto back = [&](f32 my) { const f32 t = std::clamp((r.bottom() - 4 - my) / (r.h - 8), 0.0f, 1.0f); return hz ? low * std::pow(high / low, t) : low + t * (high - low); };
        dl.rectFilled(r, st.frameBg);
        if (!hz) dl.line({ r.x, yOf(0) }, { r.right(), yOf(0) }, rgba(60, 62, 70));
        for (u32 i = 0; i < 48; ++i) { const f32 a = end * static_cast<f32>(i) / 48, b = end * static_cast<f32>(i + 1) / 48; dl.line({ xOf(a), yOf(c.at(a)) }, { xOf(b), yOf(c.at(b)) }, st.accent, 1.5f * s); }
        const auto live = e.numbers.find(c.by);
        if (const f32 x = c.by == "distance" ? e.distance : live != e.numbers.end() ? live->second : 0.0f; x <= end) dl.line({ xOf(x), r.y }, { xOf(x), r.bottom() }, rgba(120, 160, 230, 130));
        i32 over = -1;
        for (usize i = 0; i < c.points.size(); ++i)
        {
            const Vec2 p{ xOf(c.points[i].x), yOf(c.points[i].y) };
            if (m_ui.isHovering(r) && std::abs(in.mouseX - p.x) < 7 * s && std::abs(in.mouseY - p.y) < 8 * s) over = static_cast<i32>(i);
            dl.circleFilled(p, 4.0f * s, e.curve == &c && e.point == static_cast<i32>(i) ? st.accent : rgba(210, 212, 220), 12);
        }
        const Vec2 at{ (std::max)((in.mouseX - r.x - 4) / (r.w - 8), 0.0f) * end, back(in.mouseY) };
        bool changed = false;
        if (m_ui.isHovering(r))
        {
            if (in.mousePressed[0]) { e.curve = &c; e.point = over; e.drag = over >= 0; }
            if (in.mouseDoubleClicked[0] && over < 0 && c.points.size() < 16) { const auto it = std::ranges::upper_bound(c.points, at.x, {}, &Vec2::x); e.point = static_cast<i32>(it - c.points.begin()); c.points.insert(it, at); e.drag = true; changed = true; }
            if (in.mousePressed[1] && over >= 0 && c.points.size() > 1) { c.points.erase(c.points.begin() + over); e.point = -1; changed = true; }
        }
        if (e.curve == &c && e.point >= 0 && e.point < static_cast<i32>(c.points.size()))
        {
            Vec2& p = c.points[static_cast<usize>(e.point)];
            if (e.drag && in.mouseDown[0] && (in.rawDeltaX != 0 || in.rawDeltaY != 0))
            {
                const f32 from = e.point > 0 ? c.points[static_cast<usize>(e.point) - 1].x : 0.0f, to = e.point + 1 < static_cast<i32>(c.points.size()) ? c.points[static_cast<usize>(e.point) + 1].x : end;
                p = { std::clamp(at.x, from, to), at.y };
                changed = true;
            }
            changed = m_ui.dragFloat("   at", p.x, 0.02f, 0, 100000, "{:.2f}") || changed;
            m_ui.tooltip("Double-click adds a point, a right click removes one.");
            changed = m_ui.dragFloat(hz ? "   Hz" : c.to == CurveTarget::Volume ? "   dB" : "   half tones", p.y, hz ? 10.0f : 0.05f, hz ? 20.0f : -80.0f, hz ? 20000.0f : 48.0f, hz ? "{:.0f}" : "{:.1f}") || changed;
            if (changed && !e.drag) std::ranges::stable_sort(c.points, {}, &Vec2::x);
        }
        return changed;
    }

    void EditorApp::drawSoundPanel(const Rect&)
    {
        if (!m_soundEdit) m_soundEdit = std::make_shared<SoundEdit>();
        SoundEdit& e = *m_soundEdit;
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale, gap = 6.0f * s;
        const Rect all = m_ui.contentRegion();
        const platform::InputState& in = m_window->input();
        if (in.mousePressed[0] || in.mousePressed[1]) e.hasKeys = m_ui.isHovering(all);
        const f32 ratio = std::exchange(m_ui.style().labelWidthRatio, 0.46f);

        // ---- what the project has ----
        const f32 listW = 170.0f * s;
        m_ui.beginPanel("##sounds", { all.x, all.y, listW, all.h }, true, kDark);
        const f32 half = (m_ui.availableWidth() - 4) * 0.5f;
        if (m_ui.button("+ Sound", { half, 0 })) createSound(false);
        m_ui.sameLine(4);
        if (m_ui.button("+ Music", { half, 0 })) createSound(true);
        if (m_ui.button("Import a File...", { m_ui.availableWidth(), 0 }))
            if (const auto p = m_window->openFileDialog(L"Sound\0*.wav;*.mp3;*.flac;*.m4a;*.wma;*.aac\0All files\0*.*\0"))
                if (const std::string path = importSoundFile(*p); !path.empty()) createSound(false, { path });
        m_ui.tooltip("WAV, MP3, FLAC, M4A, WMA or AAC. It is copied to Content/Audio, and a sound with it is made. More files: Content Browser, Import.");
        if (m_ui.selectable("Mixer##mixer", e.open == content::AssetDatabase::idFromPath(kProjectMix))) openMixer();
        m_ui.tooltip("Content/Audio/Mixer.achmix: buses, what lowers what, snapshots");
        for (const Kind k : { Kind::Sound, Kind::Music })
        {
            m_ui.textDim(k == Kind::Sound ? "Sounds" : "Music");
            for (const u64 id : std::vector<u64>(m_assets->sounds()))
            {
                const std::string path = m_assets->pathOf(id);
                if (path.contains("://") || kindOf(path) != k) continue;
                const auto f = e.files.find(id);
                if (m_ui.selectable(m_assets->nameOf(id) + (f != e.files.end() && f->second.text != f->second.saved ? " *" : "") + "##" + path, e.open == id)) openSound(id);
                m_ui.tooltip(path);
            }
        }
        m_ui.endPanel();

        SoundEdit::File* file = e.now();
        const Rect rest{ all.x + listW + gap, all.y, all.w - listW - gap, all.h };
        if (!file)
        {
            m_ui.beginPanel("##noSound", rest, false, 0);
            m_ui.textWrapped("A sound has layers that play together; each picks one of its files, with some chance in volume and pitch. Music has states that change in time with it. Both go through the buses of the mixer.", st.textDim);
            m_ui.endPanel();
            m_ui.style().labelWidthRatio = ratio;
            return;
        }
        SoundEdit::File& f = *file;
        bool changed = false;
        if (!in.mouseDown[0] && !m_ui.anyItemActive()) { f.kept = false; e.drag = false; }
        const auto step = [&](bool forward) {
            auto& from = forward ? f.redo : f.undo;
            if (from.empty()) return;
            (forward ? f.undo : f.redo).push_back(f.text);
            std::string error;
            (void)read(f.kind, from.back(), f.doc, error);
            f.text = from.back();
            from.pop_back();
            e.curve = nullptr;
            (void)updateSoundAsset(*m_assets, e.open, f.text, error); };

        const f32 sideW = 250.0f * s;
        m_ui.beginPanel("##soundSide", { rest.x, rest.y, sideW, rest.h }, true, kDark);
        const f32 third = (m_ui.availableWidth() - 8) / 3.0f;
        if (m_ui.button("Save##sound", { third, 0 })) saveSounds();
        m_ui.sameLine(4);
        if (m_ui.button("Undo##sound", { third, 0 })) step(false);
        m_ui.sameLine(4);
        if (m_ui.button("Redo##sound", { third, 0 })) step(true);
        if (!f.error.empty()) m_ui.textWrapped(f.error, kRed);
        const Rect work{ rest.x + sideW + gap, rest.y, rest.w - sideW - gap, rest.h };
        if (f.kind == Kind::Sound) changed = drawSoundDoc(f.doc.sound, work);
        else if (f.kind == Kind::Music) changed = drawMusicDoc(f.doc.music, work);
        else changed = drawMixDoc(f.doc.mix, work);
        m_ui.style().labelWidthRatio = ratio;

        if (changed)
        {
            std::string text = write(f.kind, f.doc), error;
            if (!std::exchange(f.kept, true)) { f.undo.push_back(f.text); if (f.undo.size() > 200) f.undo.erase(f.undo.begin()); f.redo.clear(); }  // one step for each press of the mouse
            f.text = std::move(text);
            (void)updateSoundAsset(*m_assets, e.open, f.text, error);
        }
        if (!e.hasKeys || m_ui.wantsKeyboard() || m_flying) return;
        if (in.ctrl && in.pressed('S')) saveSounds();
        else if (in.ctrl && in.pressed('Z')) step(in.shift);
        else if (in.ctrl && in.pressed('Y')) step(true);
    }

    bool EditorApp::drawBus(const std::string& label, std::string& bus)
    {
        const content::SoundAsset* a = m_assets->sound(content::AssetDatabase::idFromPath(kProjectMix));
        const MixDocument& mix = a && a->mix ? *a->mix : standardMix();
        std::vector<std::string> names;
        for (const Bus& b : mix.buses) names.push_back(b.name);
        i32 at = mix.bus(bus);
        if (!m_ui.combo(label, at, names) || at < 0) return false;
        bus = names[static_cast<usize>(at)];
        return true;
    }

    // Both draw the rest of the panel at the side, close it, and draw the columns right of it.
    bool EditorApp::drawSoundDoc(Sound& d, const Rect& work)
    {
        SoundEdit& e = *m_soundEdit;
        const f32 s = m_ui.style().scale, gap = 6.0f * s;
        bool changed = false;
        // ---- listening ----
        const EditorCamera& cam = m_viewports[0].camera;
        const auto place = [&] { return cam.position.toFloat() + cam.forward() * e.distance; };
        const f32 half = (m_ui.availableWidth() - 4) * 0.5f;
        if (m_ui.button("Listen##sound", { half, 0 }))
        {
            if (d.loops()) m_audio.stop(e.playing);
            SoundCall c;
            c.sound = e.open; c.at = place(); c.preview = true;
            for (const auto& [n, w] : e.words) c.words.emplace_back(n, w);
            for (const auto& [n, v] : e.numbers) c.numbers.emplace_back(n, v);
            e.playing = m_audio.play(*m_assets, c);
        }
        m_ui.sameLine(4);
        if (m_ui.button("Stop##sound", { half, 0 })) m_audio.stop(e.playing);
        if (d.in3D) { (void)m_ui.dragFloat("Heard from (m)", e.distance, 0.1f, 0, d.farthest * 1.2f, "{:.1f}"); m_ui.tooltip("Only for listening here: how far in front of the camera it plays."); }
        m_audio.setPlace(e.playing, place());
        std::set<std::string> words, numbers;
        for (const SoundLayer& l : d.layers) { if (!l.by.empty()) words.insert(l.by); for (const SoundCurve& c : l.curves) if (!c.by.empty() && c.by != "distance") numbers.insert(c.by); }
        for (const std::string& w : words)
        {
            std::vector<std::string> cases;
            for (const SoundLayer& l : d.layers) if (l.by == w) for (const SoundCase& c : l.cases) if (std::ranges::find(cases, c.when) == cases.end()) cases.push_back(c.when);
            std::vector<std::string> shown = cases;
            for (std::string& n : shown) if (n.empty()) n = "(others)";
            i32 at = static_cast<i32>(std::ranges::find(cases, e.words[w]) - cases.begin());
            if (at >= static_cast<i32>(cases.size())) at = -1;
            if (m_ui.combo(w + "##word", at, shown) && at >= 0) e.words[w] = cases[static_cast<usize>(at)];
            m_ui.tooltip("Only for listening here: the game says it.");
        }
        for (const std::string& n : numbers) { if (m_ui.dragFloat(n + "##number", e.numbers[n], 0.05f, 0, 100000, "{:.2f}")) m_audio.setNumber(e.playing, n, e.numbers[n]); m_ui.tooltip("Only for listening here: the game says it."); }
        if (m_ui.button("Put It in the Scene##sound", { m_ui.availableWidth(), 0 })) placeSound(e.open, cam.position + cam.forward() * 4.0f);

        if (m_ui.button("Add Layer", { m_ui.availableWidth(), 0 }))
        {
            SoundLayer l;
            l.name = free("Layer", [&](const std::string& n) { return std::ranges::find(d.layers, n, &SoundLayer::name) != d.layers.end(); });
            l.cases.emplace_back();
            d.layers.push_back(std::move(l));
            changed = true;
        }
        m_ui.tooltip("Layers play together: a step and the rattle of the armour.");

        // ---- how it is heard ----
        m_ui.spacing();
        changed = drawBus("Bus", d.bus) || changed;
        changed = m_ui.dragFloat("Volume (dB)", d.volume, 0.1f, -80, 24, "{:.1f}") || changed;
        changed = m_ui.checkbox("In the World", d.in3D) || changed;
        m_ui.tooltip("Off: it is heard as it was recorded, wherever the listener is.");
        if (d.in3D)
        {
            changed = m_ui.dragFloat("Loud up to (m)", d.nearest, 0.05f, 0.05f, 1000, "{:.2f}") || changed;
            changed = m_ui.dragFloat("Silent from (m)", d.farthest, 0.25f, 0.2f, 10000, "{:.1f}") || changed;
            d.farthest = (std::max)(d.farthest, d.nearest + 0.1f);
            changed = m_ui.dragFloat("Width", d.width, 0.01f, 0, 1, "{:.2f}") || changed;
            m_ui.tooltip("0: from one point. 1: from all around.");
            changed = m_ui.dragFloat("Reverb", d.reverb, 0.01f, 0, 4, "{:.2f}") || changed;
            changed = m_ui.dragFloat("Doppler", d.doppler, 0.01f, 0, 4, "{:.2f}") || changed;
            changed = m_ui.checkbox("Walls Muffle It", d.blocked) || changed;
        }
        changed = m_ui.dragInt("Most at Once", d.most, 0.1f, 1, 256) || changed;
        i32 full = static_cast<i32>(d.whenFull);
        static const std::vector<std::string> kFull{ "Stop the Oldest", "Stop the Quietest", "Play None" };
        if (m_ui.combo("When Full", full, kFull)) { d.whenFull = static_cast<WhenFull>(full); changed = true; }
        changed = m_ui.dragFloat("Pause (s)", d.pause, 0.01f, 0, 3600, "{:.2f}") || changed;
        m_ui.tooltip("Before it can be heard again.");
        changed = m_ui.dragFloat("Priority", d.priority, 0.02f, 0.01f, 100, "{:.2f}") || changed;
        m_ui.tooltip("64 voices are mixed at once. Where there are more, the loudest are, and this counts as loudness.");
        changed = m_ui.dragFloat("Fade In (s)", d.fadeIn, 0.01f, 0, 60, "{:.2f}") || changed;
        changed = m_ui.dragFloat("Fade Out (s)", d.fadeOut, 0.01f, 0, 60, "{:.2f}") || changed;
        m_ui.tooltip("When it is stopped.");
        changed = m_ui.inputText("Subtitle", d.said) || changed;  // T25.10
        m_ui.tooltip("What is said, or [a door creaks]. \"One. | Two.\" are shown one after the other.");
        if (!d.said.empty()) changed = m_ui.inputText("Speaker", d.speaker) || changed;
        m_ui.endPanel();

        // ---- layers ----
        const f32 columnW = (std::min)(330.0f * s, (work.w - gap * static_cast<f32>((std::max<usize>)(d.layers.size(), 1) - 1)) / static_cast<f32>((std::max<usize>)(d.layers.size(), 1)));
        i32 removeLayer = -1, copyLayer = -1;
        for (usize i = 0; i < d.layers.size(); ++i)
        {
            SoundLayer& l = d.layers[i];
            m_ui.beginPanel(std::format("##soundLayer{}", i), { work.x + (columnW + gap) * static_cast<f32>(i), work.y, columnW, work.h }, true, kDark);
            if (m_ui.iconButton("##layerOn", ui::Icon::Eye, l.on, l.on ? "On" : "Off")) { l.on = !l.on; changed = true; }
            m_ui.sameLine(4);
            m_ui.leaveRight(96.0f * s);
            changed = m_ui.inputText("##layerName", l.name, true) || changed;
            m_ui.leaveRight(0);
            m_ui.sameLine(4);
            if (m_ui.button("Copy##layer", { 46.0f * s, 0 })) copyLayer = static_cast<i32>(i);
            m_ui.sameLine(4);
            if (m_ui.button("x##layer", { 22.0f * s, 0 })) removeLayer = static_cast<i32>(i);
            const auto range = [&](const char* name, f32& a, f32& b, f32 speed, f32 low, f32 high, const char* format, const char* tip) {
                if (m_ui.dragFloat(name, a, speed, low, high, format)) { b = (std::max)(a, b); changed = true; }
                m_ui.tooltip(tip);
                if (m_ui.dragFloat(std::string("   to##") + name, b, speed, low, high, format)) { a = (std::min)(a, b); changed = true; } };
            range("Volume (dB)", l.volumeLow, l.volumeHigh, 0.05f, -80, 24, "{:.1f}", "By chance between the two, each time it plays.");
            range("Pitch (half tones)", l.pitchLow, l.pitchHigh, 0.02f, -48, 48, "{:.2f}", "By chance between the two.");
            range("Delay (s)", l.delayLow, l.delayHigh, 0.005f, 0, 60, "{:.3f}", "By chance between the two.");
            changed = m_ui.dragFloat("Chance", l.chance, 0.01f, 0, 1, "{:.2f}") || changed;
            changed = m_ui.checkbox("Loops##layer", l.loops) || changed;
            static const std::vector<std::string> kOrders{ "Never Twice the Same", "Random", "In Order" };
            i32 order = static_cast<i32>(l.order);
            if (m_ui.combo("Order", order, kOrders)) { l.order = static_cast<SoundOrder>(order); changed = true; }

            // ---- files, by a word ----
            m_ui.spacing();
            bool byWord = !l.by.empty();
            if (m_ui.checkbox("Chosen by a Word", byWord)) { l.by = byWord ? "ground" : ""; changed = true; }
            m_ui.tooltip("The game says a word when it plays the sound, and that chooses the files. Footsteps say ground (Wood, Metal, Stone, Glass ..., on terrain Grass, Rock, Dirt, Snow, and Water) and move (Walk, Run, Land). Things that hit something say ground. Scripts: playSound(\"Door\", 1, \"ground\", \"Wood\").");
            if (byWord) { std::string by = l.by; if (m_ui.inputText("Word", by) && !by.empty()) { l.by = by; changed = true; } }
            i32 removeCase = -1;
            for (usize k = 0; k < l.cases.size(); ++k)
            {
                SoundCase& c = l.cases[k];
                if (!byWord && !c.when.empty()) continue;
                m_ui.pushId(100 + k);
                if (byWord)
                {
                    m_ui.leaveRight(26.0f * s);
                    changed = m_ui.inputText("When it is", c.when) || changed;
                    m_ui.tooltip("Empty: for all other words.");
                    m_ui.leaveRight(0);
                    m_ui.sameLine(4);
                    if (m_ui.button("x##case", { 22.0f * s, 0 })) removeCase = static_cast<i32>(k);
                }
                i32 removeFile = -1;
                for (usize n = 0; n < c.files.size(); ++n)
                {
                    SoundFile& sf = c.files[n];
                    m_ui.pushId(n + 1);
                    m_ui.leaveRight(26.0f * s);
                    changed = drawSoundFile(std::format("File {}", n + 1), sf.path) || changed;
                    if (!sf.path.empty() && !m_assets->audioClip(content::AssetDatabase::idFromPath(sf.path))) m_ui.tooltip("There is no such file: " + sf.path);
                    m_ui.leaveRight(0);
                    m_ui.sameLine(4);
                    if (m_ui.button("x##file", { 22.0f * s, 0 })) removeFile = static_cast<i32>(n);
                    if (c.files.size() > 1 || sf.volume != 0.0f)
                    {
                        changed = m_ui.dragFloat("   dB", sf.volume, 0.1f, -80, 24, "{:.1f}") || changed;
                        if (l.order != SoundOrder::InOrder) { changed = m_ui.dragFloat("   how often", sf.weight, 0.02f, 0, 100, "{:.2f}") || changed; m_ui.tooltip("Compared to the others: 2 is heard twice as often as 1."); }
                    }
                    m_ui.popId();
                }
                if (removeFile >= 0) { c.files.erase(c.files.begin() + removeFile); changed = true; }
                if (m_ui.button(byWord ? "Add File to This##file" : "Add File", { m_ui.availableWidth(), 0 })) { c.files.emplace_back(); changed = true; }
                m_ui.popId();
            }
            if (removeCase >= 0) { l.cases.erase(l.cases.begin() + removeCase); changed = true; }
            if (byWord && m_ui.button("Add a Word", { m_ui.availableWidth(), 0 })) { l.cases.push_back({ "Wood" }); changed = true; }
            if (!byWord && std::ranges::none_of(l.cases, [](const SoundCase& c) { return c.when.empty(); })) { l.cases.emplace_back(); changed = true; }

            // ---- curves ----
            m_ui.spacing();
            i32 removeCurve = -1;
            for (usize k = 0; k < l.curves.size(); ++k)
            {
                SoundCurve& c = l.curves[k];
                m_ui.pushId(500 + k);
                m_ui.leaveRight(26.0f * s);
                static const std::vector<std::string> kTargets{ "Volume", "Pitch", "Muffled (Hz)" };
                i32 to = static_cast<i32>(c.to);
                if (m_ui.combo("Curve for", to, kTargets) && to != static_cast<i32>(c.to)) { c.to = static_cast<CurveTarget>(to); for (Vec2& p : c.points) p.y = to == 2 ? 20000.0f : 0.0f; changed = true; }
                m_ui.leaveRight(0);
                m_ui.sameLine(4);
                if (m_ui.button("x##curve", { 22.0f * s, 0 })) removeCurve = static_cast<i32>(k);
                std::string by = c.by;
                if (m_ui.inputText("by the number", by) && !by.empty()) { c.by = by; changed = true; }
                m_ui.tooltip("\"distance\" (m) is always there. Footsteps and hits give \"speed\". Scripts: setSoundValue(playing or entity, \"rpm\", 3000).");
                changed = drawSoundCurve(c) || changed;
                m_ui.popId();
            }
            if (removeCurve >= 0) { l.curves.erase(l.curves.begin() + removeCurve); e.curve = nullptr; changed = true; }
            if (m_ui.button("Add Curve", { m_ui.availableWidth(), 0 })) { l.curves.push_back({ "speed", CurveTarget::Volume, { { 0, -12 }, { 5, 0 } } }); e.curve = nullptr; changed = true; }
            m_ui.endPanel();
        }
        if (copyLayer >= 0) { SoundLayer l = d.layers[static_cast<usize>(copyLayer)]; l.name = free(l.name, [&](const std::string& n) { return std::ranges::find(d.layers, n, &SoundLayer::name) != d.layers.end(); }); d.layers.insert(d.layers.begin() + copyLayer + 1, std::move(l)); e.curve = nullptr; changed = true; }
        if (removeLayer >= 0) { d.layers.erase(d.layers.begin() + removeLayer); e.curve = nullptr; changed = true; }
        return changed;
    }

    bool EditorApp::drawMusicDoc(Music& d, const Rect& work)
    {
        SoundEdit& e = *m_soundEdit;
        const f32 s = m_ui.style().scale, gap = 6.0f * s;
        bool changed = false;
        const bool plays = m_audio.music() == e.open;
        const f32 half = (m_ui.availableWidth() - 4) * 0.5f;
        if (m_ui.button("Listen##music", { half, 0 })) { m_audio.stopMusic(0.1f); m_audio.playMusic(*m_assets, e.open, {}, true); }
        m_ui.sameLine(4);
        if (m_ui.button("Stop##music", { half, 0 })) m_audio.stopMusic(0.5f);
        if (plays)
        {
            const f64 beats = m_audio.musicSeconds() * d.beatsPerMinute / 60.0;
            m_ui.textf("{}: bar {}, beat {}", m_audio.musicState(), static_cast<i64>(beats) / d.beatsPerBar + 1, static_cast<i64>(beats) % d.beatsPerBar + 1);
        }
        else m_ui.textDim("Quiet");
        if (m_ui.button("Put It in the Scene##music", { m_ui.availableWidth(), 0 })) placeSound(e.open, m_viewports[0].camera.position + m_viewports[0].camera.forward() * 4.0f);
        m_ui.tooltip("As a Sound Zone that is everywhere. Scripts can play it too: playMusic(\"name\")");
        if (m_ui.button("Add State", { m_ui.availableWidth(), 0 })) { d.states.push_back({ free("State", [&](const std::string& n) { return d.state(n) != nullptr; }) }); changed = true; }
        m_ui.spacing();
        changed = drawBus("Bus", d.bus) || changed;
        changed = m_ui.dragFloat("Volume (dB)", d.volume, 0.1f, -80, 24, "{:.1f}") || changed;
        changed = m_ui.dragFloat("Beats a Minute", d.beatsPerMinute, 0.1f, 10, 1000, "{:.2f}") || changed;
        changed = m_ui.dragInt("Beats in a Bar", d.beatsPerBar, 0.05f, 1, 32) || changed;
        m_ui.textWrapped("The first state whose condition is true plays; if none is, the first one without a condition.", m_ui.style().textDim);
        m_ui.endPanel();

        const f32 columnW = (std::min)(320.0f * s, (work.w - gap * static_cast<f32>((std::max<usize>)(d.states.size(), 1) - 1)) / static_cast<f32>((std::max<usize>)(d.states.size(), 1)));
        i32 removeState = -1, left = -1;
        for (usize i = 0; i < d.states.size(); ++i)
        {
            MusicState& m = d.states[i];
            const bool now = plays && m_audio.musicState() == m.name;
            m_ui.beginPanel(std::format("##musicState{}", i), { work.x + (columnW + gap) * static_cast<f32>(i), work.y, columnW, work.h }, true, now ? rgba(38, 34, 28) : kDark);
            m_ui.leaveRight(130.0f * s);
            std::string name = m.name;
            if (m_ui.inputText("##stateName", name, true) && !name.empty() && !d.state(name)) { for (MusicState& o : d.states) if (o.then == m.name) o.then = name; m.name = name; changed = true; }
            m_ui.leaveRight(0);
            m_ui.sameLine(4);
            if (m_ui.button("Go To", { 52.0f * s, 0 })) { if (plays) m_audio.setMusicState(*m_assets, m.name); else m_audio.playMusic(*m_assets, e.open, m.name, true); }
            m_ui.tooltip("Changes to it, as the game would.");
            m_ui.sameLine(4);
            if (m_ui.button("<##state", { 22.0f * s, 0 })) left = static_cast<i32>(i);
            m_ui.tooltip("Earlier states win.");
            m_ui.sameLine(4);
            if (m_ui.button("x##state", { 22.0f * s, 0 })) removeState = static_cast<i32>(i);
            changed = m_ui.inputText("While", m.when) || changed;
            m_ui.tooltip("A condition of facts, like those of quests: enemies > 0. Scripts set facts with setFact(\"enemies\", 2). Empty: when no other state fits, or when a script or zone asks for it.");
            i32 removeTrack = -1;
            for (usize n = 0; n < m.tracks.size(); ++n)
            {
                m_ui.pushId(n + 1);
                m_ui.leaveRight(26.0f * s);
                changed = drawSoundFile(std::format("Track {}", n + 1), m.tracks[n].path) || changed;
                m_ui.leaveRight(0);
                m_ui.sameLine(4);
                if (m_ui.button("x##track", { 22.0f * s, 0 })) removeTrack = static_cast<i32>(n);
                changed = m_ui.dragFloat("   dB", m.tracks[n].volume, 0.1f, -80, 24, "{:.1f}") || changed;
                m_ui.popId();
            }
            if (removeTrack >= 0) { m.tracks.erase(m.tracks.begin() + removeTrack); changed = true; }
            if (m_ui.button("Add Track", { m_ui.availableWidth(), 0 })) { m.tracks.emplace_back(); changed = true; }
            m_ui.tooltip("Tracks of a state play together. One that the next state has too simply goes on.");
            m_ui.spacing();
            static const std::vector<std::string> kChanges{ "At Once", "On the Beat", "On the Bar", "At the End" };
            i32 change = static_cast<i32>(m.change);
            if (m_ui.combo("It Begins", change, kChanges)) { m.change = static_cast<MusicChange>(change); changed = true; }
            changed = m_ui.checkbox("At the Same Place", m.samePlace) || changed;
            m_ui.tooltip("It goes on at the bar where the state before was. Off: from its start.");
            changed = m_ui.dragFloat("Fade (s)", m.fade, 0.01f, 0, 60, "{:.2f}") || changed;
            changed = m_ui.checkbox("Loops##state", m.loops) || changed;
            if (!m.loops)
            {
                std::vector<std::string> names{ "(silence)" };
                for (const MusicState& o : d.states) names.push_back(o.name);
                const auto it = std::ranges::find(names, m.then);
                i32 at = it == names.end() ? 0 : static_cast<i32>(it - names.begin());
                if (m_ui.combo("Then", at, names)) { m.then = at > 0 ? names[static_cast<usize>(at)] : std::string(); changed = true; }
            }
            changed = drawSoundFile("Over the Change", m.hit) || changed;
            m_ui.tooltip("A file that is played once when this state begins after another one.");
            m_ui.endPanel();
        }
        if (left > 0) { std::swap(d.states[static_cast<usize>(left)], d.states[static_cast<usize>(left) - 1]); changed = true; }
        if (removeState >= 0) { d.states.erase(d.states.begin() + removeState); changed = true; }
        return changed;
    }

    bool EditorApp::drawMixDoc(MixDocument& d, const Rect& work)
    {
        SoundEdit& e = *m_soundEdit;
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale, gap = 6.0f * s;
        const platform::InputState& in = m_window->input();
        const SpatialAudioStats& now = m_audio.stats();
        bool changed = false;
        m_ui.textf("{} sounds, {} voices mixed, {:.0f} % load", now.activeVoices, now.heard, now.load * 100.0);
        m_ui.textf("Reverb {:.2f}, {:.1f} s", now.reverb.volume, now.reverb.decay);
        changed = m_ui.dragFloat("Surroundings", d.surroundings, 0.01f, 0, 2, "{:.2f}") || changed;
        m_ui.tooltip("Reverb that the walls around the listener make, where no Sound Zone says something else. 0: none.");
        changed = m_ui.checkbox("Make Room", d.window) || changed;
        m_ui.tooltip("T26.13: the loudest sound comes out no louder than this, and the others go down with it, so that an explosion is loud although speakers have an end. Give loud sounds more than 0 dB. Which buses take part is said in their strips (--no-loudness-window).");
        if (d.window)
        {
            changed = m_ui.dragFloat("Loudest (dB)", d.loudest, 0.1f, -40, 0, "{:.1f}") || changed;
            m_ui.tooltip("How loud the loudest sound comes out, measured over its samples (a full sine has -3 dB). Below it nothing happens.");
            changed = m_ui.dragFloat("Range (dB)", d.range, 0.1f, 0, 80, "{:.1f}") || changed;
            m_ui.tooltip("Sounds that are quieter than the loudest one by more than this are pushed down twice as far, or away.");
            changed = m_ui.dragFloat("Back (dB/s)", d.recover, 0.1f, 1, 200, "{:.0f}") || changed;
            m_ui.textDim(now.pushed > 0.05f ? std::format("Now {:.1f} dB lower", now.pushed) : std::string("Now nothing is lowered"));
        }
        reflect::AssetRef hits{ d.hits.empty() ? 0 : content::AssetDatabase::idFromPath(d.hits) };
        if (drawAssetPicker("Hits", hits, reflect::AssetKind::Sound)) { d.hits = hits.id ? m_assets->pathOf(hits.id) : std::string(); changed = true; }
        m_ui.tooltip("Played where bodies hit something. Its word \"ground\" is the physics material, its number \"speed\" how hard it was (m/s).");
        if (m_ui.button("Add Bus", { m_ui.availableWidth(), 0 }) && d.buses.size() < kMixBuses) { d.buses.push_back({ free("Bus", [&](const std::string& n) { return d.bus(n) >= 0; }), d.buses[0].name }); changed = true; }
        std::vector<std::string> names;
        for (const Bus& b : d.buses) names.push_back(b.name);
        const auto pick = [&](const std::string& label, std::string& bus) { i32 at = d.bus(bus); if (!m_ui.combo(label, at, names) || at < 0) return false; bus = names[static_cast<usize>(at)]; return true; };

        m_ui.spacing();
        m_ui.textDim("One lowers another");
        i32 drop = -1;
        for (usize i = 0; i < d.ducks.size(); ++i)
        {
            Duck& k = d.ducks[i];
            m_ui.pushId(i + 1);
            m_ui.leaveRight(26.0f * s);
            changed = pick("While", k.by) || changed;
            m_ui.leaveRight(0);
            m_ui.sameLine(4);
            if (m_ui.button("x##duck", { 22.0f * s, 0 })) drop = static_cast<i32>(i);
            changed = pick("lower", k.bus) || changed;
            changed = m_ui.dragFloat("by (dB)", k.lower, 0.1f, -80, 0, "{:.1f}") || changed;
            changed = m_ui.dragFloat("Louder than (dB)", k.threshold, 0.1f, -80, 0, "{:.1f}") || changed;
            changed = m_ui.dragFloat("Attack (s)", k.attack, 0.005f, 0.005f, 10, "{:.3f}") || changed;
            changed = m_ui.dragFloat("Release (s)", k.release, 0.01f, 0.005f, 30, "{:.2f}") || changed;
            m_ui.popId();
        }
        if (drop >= 0) { d.ducks.erase(d.ducks.begin() + drop); changed = true; }
        if (m_ui.button("Add##duck", { m_ui.availableWidth(), 0 })) { d.ducks.push_back({ d.buses.back().name, d.buses[0].name }); changed = true; }

        m_ui.spacing();
        m_ui.textDim("Snapshots");
        m_ui.tooltip("Settings that a Sound Zone or a script turns on: mixSnapshot(\"Under Water\", true). \"Paused\" is on while the game stands still behind its menu.");
        i32 gone = -1;
        for (usize i = 0; i < d.snapshots.size(); ++i)
        {
            audio::Snapshot& k = d.snapshots[i];
            m_ui.pushId(200 + i);
            bool off = false;
            if (m_ui.collapsingHeader(k.name, false, &off))
            {
                bool on = e.snapshots.contains(k.name);
                if (m_ui.checkbox("Try It", on)) { m_audio.setSnapshot(k.name, on); if (on) e.snapshots.insert(k.name); else e.snapshots.erase(k.name); }
                std::string name = k.name;
                if (m_ui.inputText("Name", name) && !name.empty()) { k.name = name; changed = true; }
                changed = m_ui.dragFloat("Fade (s)", k.fade, 0.01f, 0, 60, "{:.2f}") || changed;
                i32 less = -1;
                for (usize n = 0; n < k.buses.size(); ++n)
                {
                    m_ui.pushId(n + 1);
                    m_ui.leaveRight(26.0f * s);
                    changed = pick("Bus", k.buses[n].bus) || changed;
                    m_ui.leaveRight(0);
                    m_ui.sameLine(4);
                    if (m_ui.button("x##snapBus", { 22.0f * s, 0 })) less = static_cast<i32>(n);
                    changed = m_ui.dragFloat("   dB", k.buses[n].volume, 0.1f, -80, 24, "{:.1f}") || changed;
                    changed = m_ui.dragFloat("   Muffled (Hz)", k.buses[n].cutoff, 20.0f, 20, 20000, "{:.0f}") || changed;
                    m_ui.popId();
                }
                if (less >= 0) { k.buses.erase(k.buses.begin() + less); changed = true; }
                if (m_ui.button("Add Bus##snap", { m_ui.availableWidth(), 0 })) { k.buses.push_back({ d.buses[0].name }); changed = true; }
            }
            if (off) gone = static_cast<i32>(i);
            m_ui.popId();
        }
        if (gone >= 0) { m_audio.setSnapshot(d.snapshots[static_cast<usize>(gone)].name, false); d.snapshots.erase(d.snapshots.begin() + gone); changed = true; }
        if (m_ui.button("Add Snapshot", { m_ui.availableWidth(), 0 })) { d.snapshots.push_back({ free("Snapshot", [&](const std::string& n) { return std::ranges::find(d.snapshots, n, &audio::Snapshot::name) != d.snapshots.end(); }) }); changed = true; }
        m_ui.endPanel();

        // ---- a strip for each bus ----
        const f32 stripW = std::clamp((work.w - gap * static_cast<f32>(d.buses.size() - 1)) / static_cast<f32>(d.buses.size()), 60.0f * s, 150.0f * s);
        const f32 ratio = std::exchange(m_ui.style().labelWidthRatio, 0.3f);
        i32 removeBus = -1;
        for (usize i = 0; i < d.buses.size(); ++i)
        {
            Bus& b = d.buses[i];
            m_ui.beginPanel(std::format("##bus{}", i), { work.x + (stripW + gap) * static_cast<f32>(i), work.y, stripW, work.h }, false, kDark);
            const std::string was = b.name;
            std::string name = b.name;
            if (m_ui.inputText("##busName", name, true) && !name.empty() && d.bus(name) < 0)
            {
                for (Bus& o : d.buses) if (o.into == was) o.into = name;
                for (Duck& k : d.ducks) { if (k.bus == was) k.bus = name; if (k.by == was) k.by = name; }
                for (audio::Snapshot& k : d.snapshots) for (SnapshotBus& x : k.buses) if (x.bus == was) x.bus = name;
                b.name = name;
                changed = true;
            }
            m_ui.tooltip("Sounds and music name the bus they go into: rename it before you use it.");
            if (i > 0)
            {
                std::vector<std::string> before(names.begin(), names.begin() + static_cast<std::ptrdiff_t>(i));
                i32 into = (std::max)(d.bus(b.into), 0);
                if (m_ui.combo("into", into, before) && into >= 0 && into < static_cast<i32>(before.size())) { b.into = before[static_cast<usize>(into)]; changed = true; }
            }
            else m_ui.textDim("speakers");
            changed = m_ui.dragFloat("Hz", b.cutoff, 20.0f, 20, 20000, "{:.0f}") || changed;
            m_ui.tooltip("Tones above it are taken away. 20000: nothing is.");
            changed = m_ui.checkbox("Yields##bus", b.window) || changed;
            m_ui.tooltip("Its sounds are in the loudness window: loud ones lower the others, and are lowered.");
            const f32 below = (i > 0 ? 2.0f : 1.0f) * (m_ui.frameHeight() + 6.0f * s);
            const f32 h = (std::max)(m_ui.contentRegion().bottom() - m_ui.cursor().y - below, 60.0f * s);
            const Rect r = m_ui.allocate(m_ui.availableWidth(), h);
            m_ui.mark(b.name + " fader", r);
            ui::DrawList& dl = m_ui.draw();
            constexpr f32 kLow = -60.0f, kHigh = 12.0f;
            const auto yOf = [&](f32 db) { return r.bottom() - 4 - std::clamp((db - kLow) / (kHigh - kLow), 0.0f, 1.0f) * (r.h - 8); };
            const f32 cx = r.x + r.w * 0.36f, mx = r.x + r.w * 0.66f, mw = 12.0f * s;
            for (const f32 db : { 12.0f, 0.0f, -12.0f, -24.0f, -36.0f, -48.0f, -60.0f }) dl.line({ cx - 10 * s, yOf(db) }, { cx + 10 * s, yOf(db) }, db == 0.0f ? rgba(130, 134, 146) : rgba(58, 60, 68));
            dl.rectFilled({ cx - 2 * s, r.y + 4, 4 * s, r.h - 8 }, st.frameBg);
            // what goes through it
            f32& meter = e.meter[i];
            meter = (std::max)(now.peak[i], meter * std::exp(-m_dt * 6.0f));
            dl.rectFilled({ mx, r.y + 4, mw, r.h - 8 }, st.frameBg);
            for (const auto& [from, to, color] : { std::tuple{ -60.0f, -12.0f, rgba(86, 170, 96) }, { -12.0f, -3.0f, rgba(214, 184, 72) }, { -3.0f, 12.0f, rgba(222, 86, 66) } })
                if (const f32 top = (std::min)(toDb(meter), to); top > from) dl.rectFilled({ mx, yOf(top), mw, yOf(from) - yOf(top) }, color);
            if (now.duck[i] < 0.98f) dl.rectFilled({ mx + mw + 3 * s, r.y + 4, 4 * s, (yOf(toDb(now.duck[i])) - yOf(0.0f)) }, rgba(120, 150, 230));
            if (m_ui.isHovering(r) && in.mousePressed[0]) { e.curve = &b; e.drag = true; }
            if (m_ui.isHovering(r) && in.mouseDoubleClicked[0]) { b.volume = 0.0f; e.drag = false; changed = true; }
            if (e.drag && e.curve == &b && in.mouseDown[0])
            {
                const f32 t = std::clamp((r.bottom() - 4 - in.mouseY) / (r.h - 8), 0.0f, 1.0f), db = t <= 0.0f ? -80.0f : std::round((kLow + t * (kHigh - kLow)) * 10.0f) / 10.0f;
                if (db != b.volume) { b.volume = db; changed = true; }
            }
            dl.roundedFilled({ cx - 13 * s, yOf(b.volume) - 5 * s, 26 * s, 10 * s }, 3 * s, e.drag && e.curve == &b ? st.accent : rgba(196, 198, 206));
            changed = m_ui.dragFloat("dB", b.volume, 0.1f, -80, 24, "{:.1f}") || changed;
            if (i > 0 && m_ui.button("Delete##bus", { m_ui.availableWidth(), 0 })) removeBus = static_cast<i32>(i);
            m_ui.endPanel();
        }
        m_ui.style().labelWidthRatio = ratio;
        if (removeBus > 0)
        {
            const Bus b = d.buses[static_cast<usize>(removeBus)];
            for (Bus& o : d.buses) if (o.into == b.name) o.into = b.into;
            std::erase_if(d.ducks, [&](const Duck& k) { return k.bus == b.name || k.by == b.name; });
            for (audio::Snapshot& k : d.snapshots) std::erase_if(k.buses, [&](const SnapshotBus& x) { return x.bus == b.name; });
            d.buses.erase(d.buses.begin() + removeBus);
            changed = true;
        }
        return changed;
    }

    // ---- samples ----------------------------------------------------------------------------------------------------------
    // Small files made by arithmetic, so that the tools can be tried without anybody's recordings: Content/Audio/Examples.
    bool makeExampleSounds(const std::string& root)
    {
        constexpr u32 kRate = 24000;
        const std::filesystem::path folder = std::filesystem::path(root) / kFolder / "Examples";
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        u32 seed = 7;
        const auto noise = [&] { seed = seed * 1664525u + 1013904223u; return static_cast<f32>(seed >> 16) / 32768.0f - 1.0f; };
        bool ok = true;
        const auto put = [&](const std::string& name, f32 seconds, const auto& at, f32 peak = 0.7f) {
            std::vector<f32> x(static_cast<usize>(seconds * kRate));
            f32 most = 1e-4f;
            for (usize i = 0; i < x.size(); ++i) { x[i] = at(static_cast<f32>(i) / kRate); most = (std::max)(most, std::abs(x[i])); }
            std::vector<i16> s(x.size());
            for (usize i = 0; i < x.size(); ++i) s[i] = static_cast<i16>(x[i] / most * peak * 32767.0f);
            ok = writeWav(folder / (name + ".wav"), s, 1, kRate) && ok; };
        const auto tone = [](f32 hz, f32 t) { return std::sin(2.0f * std::numbers::pi_v<f32> * hz * t); };
        for (u32 k = 1; k <= 3; ++k)
        {
            const f32 v = 1.0f + 0.07f * static_cast<f32>(k);
            f32 a = 0, b = 0;
            put(std::format("StepWood{}", k), 0.22f, [&](f32 t) { a += (noise() - a) * 0.25f; return a * std::exp(-t * 90) + (tone(172 * v, t) + 0.5f * tone(311 * v, t)) * std::exp(-t * 38) * 0.6f; });
            put(std::format("StepStone{}", k), 0.16f, [&](f32 t) { const f32 n = noise(); a += (n - a) * 0.6f; b += (n - b) * 0.08f; return (a - b) * (std::exp(-t * 130) + 0.35f * std::exp(-std::abs(t - 0.045f) * 160)) + tone(95 * v, t) * std::exp(-t * 60) * 0.35f; }, 0.6f);
            put(std::format("StepGrass{}", k), 0.26f, [&](f32 t) { const f32 n = noise(); a += (n - a) * 0.45f; b += (a - b) * 0.10f; return (a - b) * std::sin((std::min)(t / 0.22f, 1.0f) * std::numbers::pi_v<f32>) * (0.6f + 0.4f * noise()); }, 0.35f);
            put(std::format("StepWater{}", k), 0.34f, [&](f32 t) { const f32 n = noise(); a += (n - a) * 0.3f; const f32 drop = tone((420 + 900 * t) * v, t) * std::exp(-std::abs(t - 0.13f) * 40); return a * std::exp(-t * 14) + drop * 0.35f; }, 0.55f);
        }
        f32 low = 0, lower = 0;
        // 16 s, so it is read while it plays; the last second goes over into the first.
        std::vector<f32> wind(17 * kRate);
        for (usize i = 0; i < wind.size(); ++i)
        {
            const f32 t = static_cast<f32>(i) / kRate, gust = 0.55f + 0.25f * std::sin(t * 0.785398f) + 0.2f * std::sin(t * 1.9635f + 1.0f), cut = 0.012f + 0.03f * gust;
            low += (noise() - low) * cut;
            lower += (low - lower) * 0.004f;
            wind[i] = (low - lower) * gust;
        }
        put("Wind", 16.0f, [&](f32 t) { const usize i = static_cast<usize>(t * kRate + 0.5f); const f32 k = (std::min)(t, 1.0f); return i + 16 * kRate < wind.size() ? wind[i] * std::sqrt(k) + wind[i + 16 * kRate] * std::sqrt(1.0f - k) : wind[i]; }, 0.5f);
        // Eight seconds of music each: four bars of 4/4 at 120. Am F C G.
        constexpr f32 kChords[4][3] = { { 220.0f, 261.63f, 329.63f }, { 174.61f, 220.0f, 261.63f }, { 196.0f, 261.63f, 329.63f }, { 196.0f, 246.94f, 293.66f } }, kBass[4] = { 55.0f, 43.65f, 65.41f, 49.0f };
        put("MusicPad", 8.0f, [&](f32 t) { const u32 bar = static_cast<u32>(t / 2.0f) & 3u; const f32 in = std::fmod(t, 2.0f), env = std::sin((std::min)(in / 1.99f, 1.0f) * std::numbers::pi_v<f32>); f32 x = 0; for (const f32 hz : kChords[bar]) x += tone(hz, t) + 0.35f * tone(hz * 2.003f, t) + 0.12f * tone(hz * 3.0f, t); return x * std::sqrt((std::max)(env, 0.0f)); }, 0.4f);
        put("MusicBass", 8.0f, [&](f32 t) { const u32 bar = static_cast<u32>(t / 2.0f) & 3u; const f32 in = std::fmod(t, 0.25f); return (tone(kBass[bar] * 2, t) + 0.5f * tone(kBass[bar] * 4, t) + 0.25f * tone(kBass[bar] * 6, t)) * std::exp(-in * 9) * (std::min)(in * 400.0f, 1.0f); }, 0.55f);
        put("MusicDrums", 8.0f, [&](f32 t) {
            const f32 beat = std::fmod(t, 0.5f), eighth = std::fmod(t, 0.25f), two = std::fmod(t + 0.5f, 1.0f);
            const f32 n = noise();
            return tone(52.0f + 60.0f * std::exp(-beat * 30), beat) * std::exp(-beat * 12) + (two < 0.5f && t >= 0.5f ? n * std::exp(-two * 22) * 0.6f : 0.0f) + n * std::exp(-eighth * 70) * 0.22f; }, 0.7f);

        Sound steps;
        steps.nearest = 1.5f; steps.farthest = 30.0f; steps.most = 12;
        SoundLayer l;
        l.name = "Foot"; l.by = "ground"; l.volumeLow = -3; l.pitchLow = -1.0f; l.pitchHigh = 1.0f;
        for (const char* g : { "Wood", "Stone", "Grass", "Water" })
        {
            SoundCase c{ g };
            for (u32 k = 1; k <= 3; ++k) c.files.push_back({ std::format("{}Examples/Step{}{}.wav", kFolder, g, k) });
            l.cases.push_back(c);
        }
        l.cases.push_back({ "", l.cases[1].files });
        l.curves = { { "speed", CurveTarget::Volume, { { 0, -10 }, { 2, -4 }, { 6, 2 } } } };
        steps.layers.push_back(l);
        Sound wind2;
        wind2.bus = "Ambience"; wind2.in3D = false; wind2.fadeIn = 1.5f; wind2.fadeOut = 1.5f; wind2.most = 1;
        wind2.layers.push_back({});
        wind2.layers[0].name = "Wind"; wind2.layers[0].loops = true;
        wind2.layers[0].cases = { { "", { { std::string(kFolder) + "Examples/Wind.wav", -8 } } } };
        Music song;
        const auto track = [&](const char* n, f32 db) { return MusicTrack{ std::format("{}Examples/{}.wav", kFolder, n), db }; };
        song.states = { { "Calm", "", { track("MusicPad", -8) } }, { "Fight", "inFight", { track("MusicPad", -10), track("MusicBass", -6), track("MusicDrums", -5) } } };
        song.states[0].fade = 1.5f;
        song.states[1].fade = 0.05f;
        ok = graphWriteFileAtomic((folder / "Steps.achsound").string(), writeSound(steps)) && ok;
        ok = graphWriteFileAtomic((folder / "Wind.achsound").string(), writeSound(wind2)) && ok;
        ok = graphWriteFileAtomic((folder / "Song.achmusic").string(), writeMusic(song)) && ok;
        return ok;
    }

    // Somebody walks over wood, grass and stone into a hall, where a fight begins, and back. Everything is heard from there.
    void EditorApp::createSoundsDemoScene()
    {
        using namespace world;
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        ecs::Registry& reg = m_scene.registry();
        reg.emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        m_scene.transform(createLight(LightType::Directional)).rotation = Quat::fromEulerDegrees({ 42.0f, -50.0f, 0.0f });
        const auto box = [&](const char* name, const DVec3& at, const Vec3& size, const char* material, const Vec3& color) {
            content::MaterialAsset m;
            m.name = name;
            m.baseColor = color;
            m.roughness = 0.8f;
            const ecs::EntityId e = createPrimitive(name, m_assets->cube, m_assets->addMaterial(std::string("project://materials/Sounds Demo ") + name, m));
            m_scene.transform(e).position = at;
            m_scene.transform(e).scale = size;
            reg.emplace<ColliderComponent>(e).material = material;
            return e; };
        const Vec3 wood{ 0.36f, 0.20f, 0.09f }, grass{ 0.10f, 0.22f, 0.05f }, stone{ 0.32f, 0.31f, 0.29f };
        (void)box("Planks", { 0, -0.5, 0 }, { 8, 1, 8 }, "Wood", wood);
        (void)box("Meadow", { 0, -0.5, 8 }, { 8, 1, 8 }, "Grass", grass);
        (void)box("Hall Floor", { 0, -0.5, 20 }, { 12, 1, 16 }, "Stone", stone);
        (void)box("Hall Left", { -6, 3, 20 }, { 0.5f, 6, 16 }, "Stone", stone);
        (void)box("Hall Right", { 6, 3, 20 }, { 0.5f, 6, 16 }, "Stone", stone);
        (void)box("Hall Back", { 0, 3, 28 }, { 12, 6, 0.5f }, "Stone", stone);
        (void)box("Hall Front Left", { -3.75, 3, 12 }, { 4.5f, 6, 0.5f }, "Stone", stone);
        (void)box("Hall Front Right", { 3.75, 3, 12 }, { 4.5f, 6, 0.5f }, "Stone", stone);
        (void)box("Hall Roof", { 0, 6.2, 20 }, { 12.5f, 0.5f, 16.5f }, "Stone", stone);
        const auto ref = [&](const char* name) { return m_assets->resolve(std::string(kFolder) + "Examples/" + name, reflect::AssetKind::Sound); };
        const ecs::EntityId outside = m_scene.createEntity("Outside");
        {
            auto& z = reg.emplace<SoundZoneComponent>(outside);
            z.shape = ZoneShape::Everywhere;
            z.reverb = ZoneReverb::Keep;
            z.ambience.id = ref("Wind.achsound");
            z.music.id = ref("Song.achmusic");
        }
        const ecs::EntityId hall = m_scene.createEntity("Hall");
        m_scene.transform(hall).position = { 0, 3, 20 };
        {
            auto& z = reg.emplace<SoundZoneComponent>(hall);
            z.size = { 12, 6, 16 };
            z.priority = 1;
            z.reverb = ZoneReverb::Hall;
        }
        const ecs::EntityId who = createPrimitive("Walker", m_assets->cylinder, m_assets->resolve("builtin://material/Blue Plastic", reflect::AssetKind::Material));
        m_scene.transform(who).position = { 0, 1.0, -3 };
        m_scene.transform(who).scale = { 0.6f, 1.8f, 0.6f };
        reg.emplace<CharacterControllerComponent>(who);  // the keys win over its script
        reg.emplace<FootstepsComponent>(who).sound.id = ref("Steps.achsound");
        reg.emplace<AudioListenerComponent>(who);
        reg.emplace<ScriptComponent>(who).inlineSource =
            "var way = 1\n"
            "fn onUpdate(dt) {\n"
            "    var z = worldPos().z\n"
            "    if (z > 25) { way = -1 }\n"
            "    if (z < -3) { way = 1 }\n"
            "    move(vec3(0, 0, way * 2.6))\n"
            "}\n";
        // Its fact lets the music change.
        const ecs::EntityId fight = m_assets->classLibrary().spawn(m_scene, m_assets->resolve("Content/Classes/Library/FactZone.achclass", reflect::AssetKind::Class), { 0, 0, 22 });
        if (m_scene.isValid(fight))
        {
            reg.get<ColliderComponent>(fight).halfExtents = { 5.5f, 2, 5 };
            if (std::string* fact = reg.get<entity::ClassInstanceComponent>(fight).values.find<std::string>("fact")) *fact = "inFight";
        }
        EditorCamera& c = m_viewports[0].camera;
        c.position = { -16, 12, 1 };
        c.yaw = 0.95f;
        c.pitch = -0.52f;
        m_scene.updateTransforms();
    }
}
