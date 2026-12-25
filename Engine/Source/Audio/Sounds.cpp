#include <Acheron/Audio/Sounds.h>
#include <Acheron/Audio/Clip.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonFields.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>

namespace acheron::audio
{
    // One description of each kind of thing, for reading and for writing (Core/JsonFields.h).
    template <typename F> void describe(F& f, SoundFile& v) { f("file", v.path); f("volume", v.volume); f("weight", v.weight); }
    template <typename F> void describe(F& f, SoundCase& v) { f("when", v.when); f("files", v.files); }
    template <typename F> void describe(F& f, SoundCurve& v) { f("by", v.by); f("to", v.to); f("points", v.points); }
    template <typename F> void describe(F& f, SoundLayer& v)
    {
        f("name", v.name); f("on", v.on); f("by", v.by); f("order", v.order); f("volumeLow", v.volumeLow); f("volumeHigh", v.volumeHigh); f("pitchLow", v.pitchLow); f("pitchHigh", v.pitchHigh);
        f("delayLow", v.delayLow); f("delayHigh", v.delayHigh); f("chance", v.chance); f("loops", v.loops); f("cases", v.cases); f("curves", v.curves);
    }
    template <typename F> void describe(F& f, Sound& v)
    {
        f("bus", v.bus); f("volume", v.volume); f("in3D", v.in3D); f("nearest", v.nearest); f("farthest", v.farthest); f("width", v.width); f("blocked", v.blocked); f("doppler", v.doppler);
        f("reverb", v.reverb); f("most", v.most); f("said", v.said); f("speaker", v.speaker); f("whenFull", v.whenFull); f("pause", v.pause); f("priority", v.priority); f("fadeIn", v.fadeIn); f("fadeOut", v.fadeOut); f("layers", v.layers);
    }
    template <typename F> void describe(F& f, MusicTrack& v) { f("file", v.path); f("volume", v.volume); }
    template <typename F> void describe(F& f, MusicState& v)
    {
        f("name", v.name); f("when", v.when); f("tracks", v.tracks); f("change", v.change); f("samePlace", v.samePlace); f("fade", v.fade); f("loops", v.loops); f("then", v.then); f("hit", v.hit);
    }
    template <typename F> void describe(F& f, Music& v) { f("bus", v.bus); f("volume", v.volume); f("beatsPerMinute", v.beatsPerMinute); f("beatsPerBar", v.beatsPerBar); f("states", v.states); }
    template <typename F> void describe(F& f, Bus& v) { f("name", v.name); f("into", v.into); f("volume", v.volume); f("cutoff", v.cutoff); f("window", v.window); }
    template <typename F> void describe(F& f, Duck& v) { f("bus", v.bus); f("by", v.by); f("threshold", v.threshold); f("lower", v.lower); f("attack", v.attack); f("release", v.release); }
    template <typename F> void describe(F& f, SnapshotBus& v) { f("bus", v.bus); f("volume", v.volume); f("cutoff", v.cutoff); }
    template <typename F> void describe(F& f, Snapshot& v) { f("name", v.name); f("fade", v.fade); f("buses", v.buses); }
    template <typename F> void describe(F& f, MixDocument& v) { f("buses", v.buses); f("ducks", v.ducks); f("snapshots", v.snapshots); f("hits", v.hits); f("surroundings", v.surroundings); f("window", v.window); f("loudest", v.loudest); f("range", v.range); f("recover", v.recover); }

    namespace
    {
        using json::readFields;
        using json::writeFields;
        template <typename E> void keepIn(E& e, i32 count) { e = static_cast<E>(std::clamp(static_cast<i32>(e), 0, count - 1)); }
    }

    f32 SoundCurve::at(f32 x) const
    {
        if (points.empty()) return to == CurveTarget::Cutoff ? 20000.0f : 0.0f;
        if (x <= points.front().x) return points.front().y;
        for (usize i = 1; i < points.size(); ++i)
            if (x <= points[i].x) return points[i - 1].y + (points[i].y - points[i - 1].y) * (x - points[i - 1].x) / (std::max)(points[i].x - points[i - 1].x, 1e-6f);
        return points.back().y;
    }
    const MusicState* Music::state(std::string_view name) const
    {
        for (const MusicState& s : states) if (s.name == name) return &s;
        return nullptr;
    }
    i32 MixDocument::bus(std::string_view name) const
    {
        for (usize i = 0; i < buses.size(); ++i) if (buses[i].name == name) return static_cast<i32>(i);
        return -1;
    }
    const MixDocument& standardMix()
    {
        static const MixDocument kMix = [] {
            MixDocument m;
            m.buses = { { "Master", "" }, { "World", "Master" }, { "Ambience", "World" }, { "Music", "Master" }, { "Voice", "Master" }, { "UI", "Master" } };
            for (Bus& b : m.buses) b.window = b.name == "World" || b.name == "Ambience" || b.name == "Music";  // voices and the menu stay as they are
            m.ducks = { { "Music", "Voice" }, { "World", "Voice", -36.0f, -4.0f } };
            m.snapshots = { { "Paused", 0.25f, { { "World", -80.0f }, { "Voice", -80.0f }, { "Music", -8.0f, 900.0f } } }, { "Under Water", 0.15f, { { "World", -4.0f, 500.0f }, { "Music", -4.0f, 1200.0f } } },
                            { "Film", 0.3f, { { "World", -80.0f }, { "Voice", -80.0f }, { "Music", -80.0f } } } };  // T26.9: one over the whole screen
            return m; }();
        return kMix;
    }

    namespace { std::string s_spoken; }
    void setSpokenLanguage(std::string code) { s_spoken = std::move(code); }
    const std::string& spokenLanguage() { return s_spoken; }
    std::string spokenPath(std::string_view path, std::string_view code)
    {
        const usize dot = path.rfind('.'), slash = path.rfind('/');
        if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) return {};
        return std::format("{}.{}{}", path.substr(0, dot), code, path.substr(dot));
    }
    u64 spoken(const content::AssetDatabase& assets, u64 clip)
    {
        if (s_spoken.empty()) return clip;
        const content::AudioClipAsset* c = assets.audioClip(clip);
        if (!c) return clip;
        for (const std::string_view code : { std::string_view(s_spoken), std::string_view(s_spoken).substr(0, s_spoken.find('-')) })
            if (const u64 id = content::AssetDatabase::idFromPath(spokenPath(c->path, code)); assets.audioClip(id)) return id;
        return clip;
    }
    u32 recordedLines(const content::AssetDatabase& assets, std::string_view code)
    {
        const std::string middle = std::format(".{}.", code);
        u32 n = 0;
        for (const u64 id : assets.audioClips())
            if (const content::AudioClipAsset* c = assets.audioClip(id))
                if (const usize at = c->path.rfind(middle); at != std::string::npos && c->path.find_first_of("./", at + middle.size()) == std::string::npos)
                    n += assets.audioClip(content::AssetDatabase::idFromPath(c->path.substr(0, at) + c->path.substr(at + middle.size() - 1))) != nullptr;
        return n;
    }

    std::optional<Sound> readSound(const std::string& text, std::string& error)
    {
        auto s = readFields<Sound>(text, "AcheronSound", "a sound", error);
        if (!s) return s;
        keepIn(s->whenFull, 3);
        s->nearest  = (std::max)(s->nearest, 0.05f);
        s->farthest = (std::max)(s->farthest, s->nearest + 0.1f);
        s->most     = std::clamp(s->most, 1, 256);
        for (SoundLayer& l : s->layers)
        {
            keepIn(l.order, 3);
            if (l.cases.empty()) l.cases.emplace_back();
            for (SoundCurve& c : l.curves) { keepIn(c.to, 3); std::ranges::stable_sort(c.points, {}, &Vec2::x); }
        }
        return s;
    }
    std::string writeSound(const Sound& s) { return writeFields(s, "AcheronSound"); }
    std::optional<Music> readMusic(const std::string& text, std::string& error)
    {
        auto m = readFields<Music>(text, "AcheronMusic", "music", error);
        if (!m) return m;
        m->beatsPerMinute = std::clamp(m->beatsPerMinute, 10.0f, 1000.0f);
        m->beatsPerBar    = std::clamp(m->beatsPerBar, 1, 32);
        for (MusicState& s : m->states) keepIn(s.change, 4);
        return m;
    }
    std::string writeMusic(const Music& m) { return writeFields(m, "AcheronMusic"); }
    std::optional<MixDocument> readMix(const std::string& text, std::string& error)
    {
        auto m = readFields<MixDocument>(text, "AcheronMix", "a mixer", error);
        if (!m) return m;
        if (m->buses.empty()) m->buses = standardMix().buses;
        if (m->buses.size() > 32) m->buses.resize(32);
        // Parents stand before their children: that is the order in which nothing can go in a circle.
        m->buses[0].into.clear();
        for (usize i = 1; i < m->buses.size(); ++i)
            if (const i32 p = m->bus(m->buses[i].into); p < 0 || p >= static_cast<i32>(i)) m->buses[i].into = m->buses[0].name;
        return m;
    }
    std::string writeMix(const MixDocument& m) { return writeFields(m, "AcheronMix"); }

    bool updateSoundAsset(content::AssetDatabase& assets, u64 id, const std::string& json, std::string& error)
    {
        content::SoundAsset* a = assets.sound(id);
        if (!a) { error = "there is no such asset"; return false; }
        a->json = json;
        const auto put = [&]<typename T>(std::optional<T> v, std::shared_ptr<const T>& to) { if (!v) return false; to = std::make_shared<const T>(std::move(*v)); return true; };
        const bool ok = a->path.ends_with(kMusicExtension) ? put(readMusic(json, error), a->music) : a->path.ends_with(kMixExtension) ? put(readMix(json, error), a->mix) : put(readSound(json, error), a->sound);
        if (ok) { ++a->revision; assets.soundChanged(); }
        return ok;
    }

    u64 loadSoundFile(content::AssetDatabase& assets, const std::string& path)
    {
        std::ifstream f(std::filesystem::path(assets.contentRoot()) / path, std::ios::binary);
        if (!f) return 0;
        const std::string text((std::istreambuf_iterator<char>(f)), {});
        const u64 id = assets.addSound(path, {});
        std::string error;
        if (!updateSoundAsset(assets, id, text, error)) ACH_LOG_WARN("Audio", "{}: {}", path, error);
        return id;
    }

    FoundSounds scanSounds(content::AssetDatabase& assets)
    {
        namespace fs = std::filesystem;
        FoundSounds n;
        std::error_code ec;
        std::vector<std::string> files;
        for (auto it = fs::recursive_directory_iterator(assets.contentRoot() + "Content/Audio", ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            files.push_back(it->path().generic_string().substr(assets.contentRoot().size()));
        std::ranges::sort(files);
        for (const std::string& f : files) if (isSoundFile(f)) n.clips += loadSoundClip(assets, f) != 0;
        for (const std::string& f : files) if (f.ends_with(kSoundExtension) || f.ends_with(kMusicExtension) || f.ends_with(kMixExtension)) n.sounds += loadSoundFile(assets, f) != 0;
        return n;
    }

    std::string checkSounds(content::AssetDatabase& assets)
    {
        std::string error;
        Sound s;
        s.bus = "Voice"; s.volume = -3.5f; s.in3D = false; s.nearest = 2; s.farthest = 9; s.width = 0.25f; s.blocked = false; s.doppler = 0; s.reverb = 0.5f; s.most = 3; s.whenFull = WhenFull::PlayNone;
        s.pause = 0.2f; s.priority = 2; s.fadeIn = 0.5f; s.fadeOut = 1;
        SoundLayer l;
        l.name = "Steps"; l.on = false; l.by = "ground"; l.order = SoundOrder::InOrder; l.volumeLow = -2; l.volumeHigh = 1; l.pitchLow = -1; l.pitchHigh = 2; l.delayLow = 0.1f; l.delayHigh = 0.2f; l.chance = 0.5f; l.loops = true;
        l.cases = { { "Wood", { { "a.wav", -1, 2 }, { "b.wav" } } }, { "", { { "c.wav" } } } };
        l.curves = { { "speed", CurveTarget::Pitch, { { 0, -3 }, { 10, 5 } } } };
        s.layers.push_back(l);
        const std::string text = writeSound(s);
        const auto back = readSound(text, error);
        if (!back || writeSound(*back) != text || back->layers[0].cases[0].files[0].weight != 2.0f || back->whenFull != WhenFull::PlayNone || back->layers[0].order != SoundOrder::InOrder || back->in3D) return "a sound does not come back: " + error;
        for (const char* key : { "\"bus\"", "\"volume\"", "\"in3D\"", "\"nearest\"", "\"farthest\"", "\"width\"", "\"blocked\"", "\"doppler\"", "\"reverb\"", "\"most\"", "\"whenFull\"", "\"pause\"", "\"priority\"", "\"fadeIn\"", "\"fadeOut\"", "\"by\"", "\"order\"",
                                 "\"volumeLow\"", "\"volumeHigh\"", "\"pitchLow\"", "\"pitchHigh\"", "\"delayLow\"", "\"delayHigh\"", "\"chance\"", "\"loops\"", "\"when\"", "\"weight\"", "\"points\"", "\"to\"" })
            if (text.find(key) == std::string::npos) return std::format("{} is not written", key);
        if (std::abs(l.curves[0].at(5) - 1.0f) > 1e-5f || l.curves[0].at(-1) != -3.0f || l.curves[0].at(99) != 5.0f) return "a curve gives wrong values";
        Music m;
        m.beatsPerMinute = 90; m.beatsPerBar = 3;
        m.states = { { "Calm", "", { { "calm.wav", -2 } } }, { "Fight", "inFight", { { "calm.wav" }, { "drums.wav" } }, MusicChange::Beat, false, 0.25f, false, "Calm", "hit.wav" } };
        const auto music = readMusic(writeMusic(m), error);
        if (!music || writeMusic(*music) != writeMusic(m) || !music->state("Fight") || music->state("Fight")->then != "Calm" || music->state("Fight")->change != MusicChange::Beat || music->state("Fight")->samePlace) return "music does not come back: " + error;
        const auto mix = readMix(writeMix(standardMix()), error);
        if (!mix || writeMix(*mix) != writeMix(standardMix()) || mix->bus("Ambience") != 2 || mix->buses[2].into != "World" || mix->bus("None") != -1) return "a mixer does not come back: " + error;
        if (readSound(writeMusic(m), error) || error.empty() || readMusic("{", error) || readMix("[]", error)) return "something else was taken for a sound";
        const auto circle = readMix(R"({"format":"AcheronMix","buses":[{"name":"M"},{"name":"A","into":"B"},{"name":"B","into":"A"}]})", error);
        if (!circle || circle->buses[1].into != "M" || circle->buses[2].into != "A") return "buses in a circle stay in a circle";
        const u64 id = assets.addSound("selftest://One.achsound", {});
        if (!updateSoundAsset(assets, id, text, error) || !assets.sound(id)->sound || updateSoundAsset(assets, id, "{", error) || !assets.sound(id)->sound) return "a broken text takes the sound away";
        return {};
    }
}
