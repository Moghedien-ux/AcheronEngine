#include <Acheron/Game/GameScreens.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Game/Texts.h>
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Render/LivePictures.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Story/Story.h>
#include <Acheron/World/CameraShake.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/WorldMap.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>

namespace acheron::game
{
    using render::RenderSettings;

    namespace
    {
        struct Switch { const char* key; bool RenderSettings::* field; };
        // On top of a preset; whatever the player switches here is stored by name.
        constexpr Switch kSwitches[] = {
            { "dynamicResolution", &RenderSettings::dynamicResolution }, { "reflections", &RenderSettings::rtReflections }, { "motionBlur", &RenderSettings::motionBlur },
            { "depthOfField", &RenderSettings::depthOfField }, { "clouds", &RenderSettings::volumetricClouds } };
        constexpr u64 kFirst = 3;
        constexpr f32 kRates[] = { 30.0f, 60.0f, 90.0f, 120.0f };
        constexpr const char* kWays[] = { "Forward", "Back", "Left", "Right" };

        // A project whose menu is missing or damaged can still be left.
        constexpr std::string_view kPlainMenu = R"({"format":"AcheronInterface","version":1,"name":"Menu","reference":[1600,900],"pausesGame":true,"takesInput":true,"showsMouse":true,
            "root":{"type":"panel","id":1,"name":"Shade","anchors":[0,0,1,1],"background":"#0000006e","children":[
            {"type":"column","id":2,"name":"Menu","anchors":[0.5,0.5,0.5,0.5],"pivot":[0.5,0.5],"size":[360,0],"background":"#18191df0","padding":[20,20,20,20],"spacing":10,"children":[
            {"type":"text","id":3,"name":"Title","fontSize":26,"bindings":{"text":"title"}},
            {"type":"button","id":4,"name":"Resume","label":"Resume","anchors":[0,0,1,0],"events":{"clicked":"close"}},
            {"type":"button","id":5,"name":"Quit","label":"Quit","anchors":[0,0,1,0],"events":{"clicked":"quit"}}]}]}})";

        constexpr std::string_view kPlainSubtitles = R"({"format":"AcheronInterface","version":1,"name":"Subtitles","reference":[1600,900],"safeArea":[40,30],"subtitle":true,
            "root":{"type":"panel","id":1,"name":"Screen","anchors":[0,0,1,1],"background":"#00000000","children":[
            {"type":"list","id":2,"name":"Lines","list":"subtitles","anchors":[0.5,1,0.5,1],"pivot":[0.5,1],"size":[1000,0],"spacing":4,"children":[
            {"type":"text","id":3,"name":"Line","fontSize":24,"wrap":true,"align":"center","anchors":[0,0,1,0],"padding":[12,6,12,6],"background":"#000000a0","bindings":{"text":"row.text"}}]}]}})";

        // What this file writes on the screen itself.
        constexpr const char* kOwnTexts[] = { "Forward", "Back", "Left", "Right", "Press the new key or mouse button. Esc: leave it.", "Press the new button of the gamepad. Esc: leave it.",
            "Choose a key to change it.", "{} also does: {}", "(empty)", "Left Stick", "Right Stick", "yes", "no", "Space", "Shift", "Ctrl", "Escape", "Enter", "Left Mouse", "Right Mouse", "Middle Mouse",
            "Loading", "Getting ready for this graphics card. The next start is quick." };

        [[nodiscard]] std::optional<std::string> textOf(const std::filesystem::path& file)
        {
            std::ifstream in(file, std::ios::binary);
            if (!in) return std::nullopt;
            return std::string{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
        }

        [[nodiscard]] std::string describe(const SaveInfo& s)
        {
            std::tm t{};
            const std::time_t at = static_cast<std::time_t>(s.savedAt);
            localtime_s(&t, &at);
            const i64 minutes = static_cast<i64>(s.playTime / 60.0);
            return std::format("{}   {:04}-{:02}-{:02} {:02}:{:02}   {}:{:02} h", s.note.empty() ? std::filesystem::path(s.level).stem().string() : s.note, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, minutes / 60, minutes % 60);
        }

        [[nodiscard]] f64 numberOf(const FactValue& v) { if (const auto* n = std::get_if<f64>(&v)) return *n; const auto* b = std::get_if<bool>(&v); return b && *b ? 1.0 : 0.0; }
        [[nodiscard]] bool yes(const FactValue& v) { return numberOf(v) != 0.0; }

        struct Around { RenderSettings* graphics; bool* vsync; platform::InputMap& controls; std::optional<render::QualityPreset>* preset; PlayerOptions& options; bool window; };
        struct Setting
        {
            const char* name;
            enum class Of : u8 { Graphics, Vsync, Controls, Options, Window } of;
            FactValue (*get)(const Around&);
            void (*set)(Around&, const FactValue&);
        };
        template <usize I> constexpr Setting switchOf()
        {
            return { kSwitches[I].key, Setting::Of::Graphics, [](const Around& a) -> FactValue { return a.graphics->*kSwitches[I].field; }, [](Around& a, const FactValue& v) { a.graphics->*kSwitches[I].field = yes(v); } };
        }
        constexpr Setting kSettings[] = {
            { "quality", Setting::Of::Graphics, [](const Around& a) -> FactValue { const auto p = render::activeQualityPreset(*a.graphics); return static_cast<f64>(p ? static_cast<u32>(*p) : render::kQualityPresets); },
              [](Around& a, const FactValue& v) {
                  const f64 n = numberOf(v);
                  if (n < 0 || n >= static_cast<f64>(render::kQualityPresets)) return;  // "Custom" is what the switches make of it
                  *a.preset = static_cast<render::QualityPreset>(static_cast<u32>(n));
                  render::applyQualityPreset(*a.graphics, **a.preset);
              } },
            { "renderScale", Setting::Of::Graphics, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.graphics->renderScale * 100.0f)); }, [](Around& a, const FactValue& v) { a.graphics->renderScale = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.5f, 1.0f); } },
            switchOf<0>(), switchOf<1>(), switchOf<2>(), switchOf<3>(), switchOf<4>(),
            { "targetFps", Setting::Of::Graphics, [](const Around& a) -> FactValue { f64 rate = 1; for (u32 i = 0; i < 4; ++i) if (std::abs(1000.0f / kRates[i] - a.graphics->drsTargetMs) < 1.0f) rate = i; return rate; },
              [](Around& a, const FactValue& v) { a.graphics->drsTargetMs = 1000.0f / kRates[static_cast<usize>(std::clamp(numberOf(v), 0.0, 3.0))]; } },
            { "vsync", Setting::Of::Vsync, [](const Around& a) -> FactValue { return *a.vsync; }, [](Around& a, const FactValue& v) { *a.vsync = yes(v); } },
            { "lowLatency", Setting::Of::Graphics, [](const Around& a) -> FactValue { return a.graphics->latencyMode == 2; }, [](Around& a, const FactValue& v) { a.graphics->latencyMode = yes(v) ? 2u : 1u; } },
            { "fpsLimit", Setting::Of::Graphics, [](const Around& a) -> FactValue { f64 limit = 0; for (u32 i = 0; i < 4; ++i) if (std::abs(kRates[i] - a.graphics->fpsLimit) < 0.5f) limit = i + 1; return limit; },
              [](Around& a, const FactValue& v) { const usize i = static_cast<usize>(std::clamp(numberOf(v), 0.0, 4.0)); a.graphics->fpsLimit = i > 0 ? kRates[i - 1] : 0.0f; } },
            { "mouseSpeed", Setting::Of::Controls, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.controls.mouseSpeed * 100.0f)); }, [](Around& a, const FactValue& v) { a.controls.mouseSpeed = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.1f, 3.0f); } },
            { "stickSpeed", Setting::Of::Controls, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.controls.padSpeed * 100.0f)); }, [](Around& a, const FactValue& v) { a.controls.padSpeed = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.1f, 3.0f); } },
            { "invertY", Setting::Of::Controls, [](const Around& a) -> FactValue { return a.controls.invertY; }, [](Around& a, const FactValue& v) { a.controls.invertY = yes(v); } },
            // T25.10
            { "brightness", Setting::Of::Graphics, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.graphics->brightness * 100.0f)); }, [](Around& a, const FactValue& v) { a.graphics->brightness = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.5f, 1.8f); } },
            { "colorVision", Setting::Of::Graphics, [](const Around& a) -> FactValue { return static_cast<f64>(a.graphics->colorVision); }, [](Around& a, const FactValue& v) { a.graphics->colorVision = static_cast<u32>(std::clamp(numberOf(v), 0.0, 3.0)); } },
            { "colorVisionStrength", Setting::Of::Graphics, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.graphics->colorVisionStrength * 100.0f)); }, [](Around& a, const FactValue& v) { a.graphics->colorVisionStrength = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.0f, 1.0f); } },
            { "fullscreen", Setting::Of::Window, [](const Around& a) -> FactValue { return a.options.fullscreen; }, [](Around& a, const FactValue& v) { a.options.fullscreen = yes(v); } },
            { "subtitles", Setting::Of::Options, [](const Around& a) -> FactValue { return a.options.subtitles; }, [](Around& a, const FactValue& v) { a.options.subtitles = yes(v); } },
            { "subtitleBack", Setting::Of::Options, [](const Around& a) -> FactValue { return a.options.subtitleBack; }, [](Around& a, const FactValue& v) { a.options.subtitleBack = yes(v); } },
            { "subtitleSize", Setting::Of::Options, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.options.subtitleScale * 100.0f)); }, [](Around& a, const FactValue& v) { a.options.subtitleScale = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.5f, 3.0f); } },
            { "textSize", Setting::Of::Options, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.options.textScale * 100.0f)); }, [](Around& a, const FactValue& v) { a.options.textScale = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.5f, 2.0f); } },
            { "vibration", Setting::Of::Options, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.options.vibration * 100.0f)); }, [](Around& a, const FactValue& v) { a.options.vibration = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.0f, 1.0f); } },
            { "cameraShake", Setting::Of::Options, [](const Around& a) -> FactValue { return static_cast<f64>(std::round(a.options.shake * 100.0f)); }, [](Around& a, const FactValue& v) { a.options.shake = std::clamp(static_cast<f32>(numberOf(v)) / 100.0f, 0.0f, 1.0f); } } };

        [[nodiscard]] bool there(const Setting& s, const Around& a) { return s.of == Setting::Of::Graphics ? a.graphics != nullptr : s.of == Setting::Of::Vsync ? a.vsync != nullptr : s.of != Setting::Of::Window || a.window; }
    }

    GameScreens::GameScreens(GameSession& session) : m_session(session), m_fonts(std::make_unique<achui::Fonts>())
    {
        screens.host.settings = &settings;
        screens.host.action   = [this](const std::string& action, u32) { act(action); };
    }
    GameScreens::~GameScreens() = default;

    void GameScreens::setUpload(std::function<void(ui::Font&)> upload) { m_fonts = std::make_unique<achui::Fonts>(std::move(upload)); }

    // ---- what the player chose ------------------------------------------------------------------------------------------
    bool GameScreens::loadSettings(const std::filesystem::path& file, RenderSettings& s, bool& vsync, std::optional<render::QualityPreset>& preset, PlayerOptions* options)
    {
        const auto text = textOf(file);
        if (!text) return false;
        const auto json = JsonValue::parse(*text);
        if (!json) { ACH_LOG_WARN("Player", "'{}' is not readable, using the default settings.", file.string()); return false; }
        const JsonValue& j = *json;
        preset = render::parseQualityPreset(j["preset"].asString());
        if (preset) render::applyQualityPreset(s, *preset);
        s.renderScale = std::clamp(static_cast<f32>(j["renderScale"].asNumber(s.renderScale)), 0.5f, 1.0f);
        s.drsTargetMs = std::clamp(static_cast<f32>(j["targetMs"].asNumber(s.drsTargetMs)), 2.0f, 100.0f);
        for (const Switch& w : kSwitches) s.*w.field = j[w.key].asBool(s.*w.field);
        vsync = j["vsync"].asBool(vsync);
        s.latencyMode = j["lowLatency"].asBool(s.latencyMode == 2) ? 2u : 1u;
        s.fpsLimit = std::clamp(static_cast<f32>(j["fpsLimit"].asNumber(s.fpsLimit)), 0.0f, 1000.0f);
        s.brightness = std::clamp(static_cast<f32>(j["brightness"].asNumber(s.brightness)), 0.5f, 1.8f);
        s.colorVision = (std::min)(j["colorVision"].asUint(s.colorVision), 3u);
        s.colorVisionStrength = std::clamp(static_cast<f32>(j["colorVisionStrength"].asNumber(s.colorVisionStrength)), 0.0f, 1.0f);
        if (options) options->fromJson(j["player"]);
        return true;
    }

    // ---- T25.10: language, sound, reading ----------------------------------------------------------------------------------
    JsonValue PlayerOptions::toJson() const
    {
        JsonValue::Object v;
        for (const auto& [bus, volume] : volumes) v[bus] = static_cast<f64>(volume);
        return JsonValue(JsonValue::Object{ { "language", language }, { "fullscreen", fullscreen }, { "volumes", JsonValue(std::move(v)) }, { "subtitles", subtitles }, { "subtitleBack", subtitleBack },
            { "subtitleSize", static_cast<f64>(subtitleScale) }, { "textSize", static_cast<f64>(textScale) }, { "cameraShake", static_cast<f64>(shake) }, { "vibration", static_cast<f64>(vibration) }, { "voices", voices } });
    }
    void PlayerOptions::fromJson(const JsonValue& j)
    {
        if (!j.isObject()) return;
        const auto number = [&](const char* key, f32& to, f32 least, f32 most) { to = std::clamp(static_cast<f32>(j[key].asNumber(to)), least, most); };
        if (j["language"].isString()) language = j["language"].asString();
        fullscreen   = j["fullscreen"].asBool(fullscreen);
        subtitles    = j["subtitles"].asBool(subtitles);
        subtitleBack = j["subtitleBack"].asBool(subtitleBack);
        number("subtitleSize", subtitleScale, 0.5f, 3.0f);
        number("textSize", textScale, 0.5f, 2.0f);
        number("cameraShake", shake, 0.0f, 1.0f);
        number("vibration", vibration, 0.0f, 1.0f);
        if (j["voices"].isString()) voices = j["voices"].asString();
        if (j["volumes"].isObject()) for (const auto& [bus, v] : j["volumes"].asObject()) volumes[bus] = std::clamp(static_cast<f32>(v.asNumber(1.0)), 0.0f, 1.0f);
    }

    std::span<const char* const> GameScreens::ownTexts() noexcept { return kOwnTexts; }

    std::vector<std::string> GameScreens::buses() const
    {
        std::vector<std::string> out;
        const audio::MixDocument* mix = &audio::standardMix();
        if (screens.host.assets)
            if (const auto* a = screens.host.assets->sound(content::AssetDatabase::idFromPath(audio::kProjectMix)); a && a->mix) mix = a->mix.get();
        for (const audio::Bus& b : mix->buses) out.push_back(b.name);
        return out;
    }

    void GameScreens::chooseLanguage(const std::string& code)
    {
        options.language = code;
        m_graphicsDirty  = true;
        applyOptions();
        settings.set("language", static_cast<f64>(texts().current()));  // or the open menu would set it back
    }

    void GameScreens::applyOptions()
    {
        (void)texts().use(options.language.empty() ? systemLanguage() : options.language);
        world::setCameraShakeStrength(options.shake);
        achui::Host& h = screens.host;
        h.textScale     = options.textScale;
        h.subtitleScale = options.subtitleScale;
        if (m_systems) for (const auto& [bus, v] : options.volumes) m_systems->audio.setBusVolume(bus, v);
        std::vector<std::string> names;
        for (const Language& l : texts().languages()) names.push_back(l.name);
        h.choices["languages"] = std::move(names);
        // T26.13: "As the texts", then those somebody recorded.
        audio::setSpokenLanguage(options.voices.empty() ? texts().code() : options.voices);
        std::vector<std::string> spoken{ tr("As the texts") };
        m_spoken.clear();
        for (const Language& l : texts().languages())
            if (m_spoken.empty() || (h.assets && audio::recordedLines(*h.assets, l.code) > 0)) { m_spoken.push_back(l.code); spoken.push_back(l.name); }
        h.choices["voices"] = std::move(spoken);
    }

    void GameScreens::subtitle(std::string text, f32 seconds, std::string speaker, u64 playing)
    {
        // "One. | Two." share the time by their length.
        const std::string all = tr(text);
        const f32 whole = (std::max)(seconds, 0.0f);
        usize letters = 0;
        for (const char c : all) letters += c != '|';
        f32 at = m_lineTime;
        for (usize start = 0; start <= all.size() && letters > 0;)
        {
            const usize end = (std::min)(all.find('|', start), all.size());
            const usize a = all.find_first_not_of(' ', start), b = end > start ? all.find_last_not_of(' ', end - 1) : std::string::npos;
            const f32 time = whole > 0.0f ? whole * static_cast<f32>(end - start) / static_cast<f32>(letters) : 1.5f + 0.06f * static_cast<f32>(end - start);
            if (a != std::string::npos && a < end && b != std::string::npos && b >= a && m_lines.size() < 64) m_lines.push_back({ tr(speaker), all.substr(a, b - a + 1), at, at + (std::max)(time, 0.8f), playing });
            at += time;
            start = end + 1;
        }
    }

    void GameScreens::showSubtitles(f32 dt)
    {
        if (!m_systems) return;
        const bool talking = m_session.story().talk().active;  // the line of a conversation is on the screen already
        for (audio::SpatialAudio::Said& s : m_systems->audio.takeSaid()) if (!talking && !m_session.story().inCutscene()) subtitle(std::move(s.text), s.seconds, std::move(s.speaker), s.playing);
        if (!screens.pausesGame()) m_lineTime += dt;
        const render::FilmLine* film = showsFilm() && live ? live->filmLine() : nullptr;  // T26.9
        // It goes when it was read, or when whoever speaks is silent before.
        const usize before = m_lines.size();
        std::erase_if(m_lines, [&](const Line& l) { return m_lineTime >= l.until || (l.playing && m_lineTime > l.from + 0.8f && !m_systems->audio.isPlaying(l.playing)); });
        std::string shown;
        std::vector<achui::Row> rows;
        if (options.subtitles && showsFilm()) { if (film) { shown = film->text; rows.push_back({ { { "text", film->text }, { "speaker", std::string() }, { "said", film->text } } }); } }
        else if (options.subtitles)
            for (const Line& l : m_lines)
            {
                if (l.from > m_lineTime || rows.size() >= 3) continue;
                std::string text = l.speaker.empty() ? l.text : l.speaker + ": " + l.text;
                shown += text + '\n';
                rows.push_back({ { { "text", std::move(text) }, { "speaker", l.speaker }, { "said", l.text } } });
            }
        if (before == 0 && m_shownLines.empty() && !film) return;
        if (shown == m_shownLines) return;
        m_shownLines = std::move(shown);
        if (rows.empty()) { (void)screens.close("Subtitles"); return; }
        screens.host.setList("subtitles", std::move(rows));
        if (achui::Runtime* r = screens.find("Subtitles"); r && r->isOpen()) return;
        if (screens.host.assets && screens.host.assets->script(content::AssetDatabase::idFromPath(achui::interfacePath("Subtitles")))) (void)screens.open("Subtitles");
        else (void)screens.openText(achui::interfacePath("Subtitles"), kPlainSubtitles);
    }

    void GameScreens::loadControls()
    {
        m_session.controls = m_session.project.input;
        const auto text = settingsFile.empty() ? std::nullopt : textOf(settingsFile.parent_path() / "controls.json");
        if (!text) return;
        if (const auto json = JsonValue::parse(*text)) m_session.controls.apply(*json);
        else ACH_LOG_WARN("Player", "controls.json is not readable, using the standard keys.");
    }

    void GameScreens::store(bool now)
    {
        if (!now || settingsFile.empty()) return;  // not at every step of a slider
        if (std::exchange(m_graphicsDirty, false) && graphics)
        {
            JsonValue::Object o;
            if (preset) o["preset"] = render::kQualityPresetNames[static_cast<u32>(*preset)];
            o["renderScale"] = static_cast<f64>(graphics->renderScale);
            o["targetMs"]    = static_cast<f64>(graphics->drsTargetMs);
            for (const Switch& w : kSwitches) o[w.key] = graphics->*w.field;
            if (vsync) o["vsync"] = *vsync;
            o["lowLatency"] = graphics->latencyMode == 2;
            o["fpsLimit"]   = static_cast<f64>(graphics->fpsLimit);
            o["brightness"] = static_cast<f64>(graphics->brightness);
            o["colorVision"] = static_cast<f64>(graphics->colorVision);
            o["colorVisionStrength"] = static_cast<f64>(graphics->colorVisionStrength);
            o["player"]     = options.toJson();
            std::ofstream out(settingsFile, std::ios::binary | std::ios::trunc);
            out << json::write(JsonValue(std::move(o)));
            if (!out) ACH_LOG_WARN("Player", "Could not write '{}'.", settingsFile.string());
        }
        if (std::exchange(m_controlsDirty, false))
        {
            std::ofstream out(settingsFile.parent_path() / "controls.json", std::ios::binary | std::ios::trunc);
            out << json::write(m_session.controls.difference(m_session.project.input));
            if (!out) ACH_LOG_WARN("Player", "Could not write controls.json.");
        }
    }

    void GameScreens::showSettings(Facts& into) const
    {
        const Around a{ graphics, vsync, m_session.controls, nullptr, const_cast<PlayerOptions&>(options), hasWindow };
        into.set("window", hasWindow);
        into.set("language", static_cast<f64>(texts().current()));
        into.set("languages", static_cast<f64>(texts().languages().size()));
        const std::vector<std::string>& spoken = m_spoken;
        const auto voice = std::find(spoken.begin(), spoken.end(), options.voices);
        into.set("voices", options.voices.empty() || voice == spoken.end() ? 0.0 : static_cast<f64>(voice - spoken.begin() + 1));
        into.set("voiceLanguages", static_cast<f64>(spoken.size()));
        for (const std::string& bus : buses()) { const auto it = options.volumes.find(bus); into.set("volume." + bus, static_cast<f64>(std::round((it == options.volumes.end() ? 1.0f : it->second) * 100.0f))); }
        for (const Setting& s : kSettings) if (there(s, a)) into.set(s.name, s.get(a));
        into.set("picture", graphics != nullptr);
        into.set("playerSaves", m_session.running() && m_session.project.playerSaves);
        into.set("canLoad", m_session.running());
        into.set("saving", m_session.saving());
        into.set("trouble", m_trouble);  // T26.14
        into.set("hasTrouble", !m_trouble.empty());
        into.set("gpuMs", static_cast<f64>(std::round(m_gpuMs * 10.0f) / 10.0f));
        into.set("note", !m_waiting.action.empty() ? tr(m_waiting.pad ? "Press the new button of the gamepad. Esc: leave it." : "Press the new key or mouse button. Esc: leave it.")
                                                       : (m_note.empty() ? tr("Choose a key to change it.") : m_note));
    }

    void GameScreens::takeSettings()
    {
        Around a{ graphics, vsync, m_session.controls, &preset, options, hasWindow };
        bool changed = false;
        if (const FactValue* f = settings.find("language"); f && numberOf(*f) >= 0 && static_cast<usize>(numberOf(*f)) < texts().languages().size() && static_cast<usize>(numberOf(*f)) != texts().current())
        {
            options.language = texts().languages()[static_cast<usize>(numberOf(*f))].code;
            changed = true;
        }
        if (const FactValue* f = settings.find("voices"))
        {
            const std::vector<std::string>& spoken = m_spoken;
            const f64 n = numberOf(*f);
            const std::string wanted = n >= 1.0 && n <= static_cast<f64>(spoken.size()) ? spoken[static_cast<usize>(n) - 1] : std::string();
            if (wanted != options.voices && (n >= 1.0 || std::find(spoken.begin(), spoken.end(), options.voices) != spoken.end())) { options.voices = wanted; changed = true; }
        }
        for (const std::string& bus : buses())
        {
            const FactValue* f = settings.find("volume." + bus);
            const auto it = options.volumes.find(bus);
            if (!f || std::round((it == options.volumes.end() ? 1.0f : it->second) * 100.0f) == static_cast<f32>(numberOf(*f))) continue;
            options.volumes[bus] = std::clamp(static_cast<f32>(numberOf(*f)) / 100.0f, 0.0f, 1.0f);
            changed = true;
        }
        // First which ones differ, then set them: a preset changes others, and those are not the player's.
        bool differs[std::size(kSettings)]{};
        for (usize i = 0; i < std::size(kSettings); ++i)
        {
            const FactValue* f = there(kSettings[i], a) ? settings.find(kSettings[i].name) : nullptr;
            differs[i] = f && numberOf(*f) != numberOf(kSettings[i].get(a));
        }
        for (usize i = 0; i < std::size(kSettings); ++i)
        {
            if (!differs[i]) continue;
            kSettings[i].set(a, *settings.find(kSettings[i].name));
            if (kSettings[i].of == Setting::Of::Controls) m_controlsDirty = true;
            else if (kSettings[i].of == Setting::Of::Options || kSettings[i].of == Setting::Of::Window) changed = true;
            else m_graphicsDirty = m_graphicsChanged = true;
        }
        if (!changed) return;
        m_graphicsDirty = true;  // one file for all of it
        applyOptions();
    }

    // ---- keys -----------------------------------------------------------------------------------------------------------
    void GameScreens::listControls()
    {
        std::vector<achui::Row> rows;
        const auto keys = [&](const platform::InputAction& a, usize way, bool pad) -> std::string {
            if (m_waiting.action == a.name && m_waiting.way == way && m_waiting.pad == pad) return "...";
            std::string shown;
            for (const std::string& k : a.keys[way]) if (platform::isPadKey(k) == pad) shown += (shown.empty() ? "" : ", ") + platform::keyLabel(k);
            return shown.empty() ? "-" : shown;
        };
        const auto row = [&](const platform::InputAction& a, std::string label, usize way) {
            rows.push_back({ { { "label", std::move(label) }, { "key", keys(a, way, false) }, { "pad", keys(a, way, true) }, { "hasKey", true },
                               { "keyAction", std::format("rebind:{} {} key", a.name, way) }, { "padAction", std::format("rebind:{} {} pad", a.name, way) } } });
        };
        for (const platform::InputAction& a : m_session.controls.actions())
        {
            if (!a.stick) { row(a, a.label, 0); continue; }
            if (std::any_of(a.keys.begin(), a.keys.end(), [](const auto& k) { return !k.empty(); })) for (usize w = 0; w < 4; ++w) row(a, std::format("{}: {}", texts().get(a.label), texts().get(kWays[w])), w);
            rows.push_back({ { { "label", a.label }, { "key", std::string("-") }, { "hasKey", false }, { "keyAction", std::string() },
                               { "pad", std::string(a.padStick == "left" ? "Left Stick" : (a.padStick == "right" ? "Right Stick" : "-")) }, { "padAction", "stick:" + a.name } } });
        }
        screens.host.setList("controls", std::move(rows));
    }

    void GameScreens::takeKey(const platform::InputState& input)
    {
        // What asked for it is over first.
        const std::string key = platform::keyPressedNow(input);
        const platform::InputAction* old = m_session.controls.find(m_waiting.action);
        if (!m_waiting.armed) { m_waiting.armed = !input.mouseDown[0] && key.empty(); return; }
        if (key.empty() && old) return;
        if (old && key != "Escape")
        {
            if (platform::isPadKey(key) != m_waiting.pad) return;
            platform::InputAction a = *old;
            std::vector<std::string>& keys = a.keys[m_waiting.way];
            std::erase_if(keys, [&](const std::string& k) { return platform::isPadKey(k) == m_waiting.pad; });
            keys.insert(m_waiting.pad ? keys.end() : keys.begin(), key);
            m_note.clear();
            std::string others;
            for (const std::string& other : m_session.controls.usersOf(key, a.name)) others += (others.empty() ? "" : ", ") + tr(other);
            if (!others.empty())
            {
                m_note = tr("{} also does: {}");
                for (const std::string& part : { tr(platform::keyLabel(key)), others }) if (const usize at = m_note.find("{}"); at != std::string::npos) m_note.replace(at, 2, part);
            }
            (void)m_session.controls.set(std::move(a));
            m_controlsDirty = true;
        }
        m_waiting = {};
        listControls();
    }

    // ---- saves ----------------------------------------------------------------------------------------------------------
    void GameScreens::listSaves()
    {
        m_savedSeen = m_session.saved();
        const std::vector<SaveInfo> all = game::listSaves(m_session.folder);
        std::vector<achui::Row> saves, slots;
        for (const SaveInfo& s : all)
        {
            const std::string need = m_session.missing(s);  // T26.14
            saves.push_back({ { { "slot", s.slot }, { "text", need.empty() ? describe(s) : std::format("{}   ({}: {})", describe(s), tr("needs"), need) } } });
        }
        for (i32 i = 1; i <= 8; ++i)
        {
            const std::string slot = std::format("slot{}", i);
            const auto it = std::find_if(all.begin(), all.end(), [&](const SaveInfo& s) { return s.slot == slot; });
            slots.push_back({ { { "slot", slot }, { "text", it == all.end() ? std::format("{}   {}", i, texts().get("(empty)")) : std::format("{}   {}", i, describe(*it)) } } });
        }
        settings.set("saves", static_cast<f64>(saves.size()));
        screens.host.setList("saves", std::move(saves));
        screens.host.setList("slots", std::move(slots));
        std::vector<achui::Row> more;
        for (const GameSession::ScreenRow& a : m_session.addOns())
            more.push_back({ a });
        screens.host.setList("addOns", std::move(more));
    }

    // ---- the run --------------------------------------------------------------------------------------------------------
    void GameScreens::begin(const GameSystems& systems)
    {
        m_systems = &systems;
        achui::Host& h = screens.host;
        h.facts    = &systems.entities.facts;
        h.scene    = &systems.scene;
        h.assets   = &systems.assets;
        h.entities = &systems.entities;
        h.title    = m_session.project.name;
        h.lists.clear();
        screens.clear();
        m_waiting = {};
        m_active = false;
        m_lines.clear();
        m_shownLines.clear();
        if (live) live->clear();  // T26.9: the screens of the level before
        applyOptions();
        showSettings(settings);
        if (showHud && !m_session.project.hud.empty()) (void)screens.open(m_session.project.hud);
    }

    void GameScreens::end()
    {
        stopFilm();
        if (live) live->clear();
        screens.clear();
        m_waiting = {};
        m_active = false;
        screens.host.facts = nullptr;
        screens.host.scene = nullptr;
        screens.host.entities = nullptr;
        m_systems = nullptr;
    }

    void GameScreens::openMenu(i32 page)
    {
        const std::string path = m_session.project.menu.empty() ? std::string("GameMenu") : m_session.project.menu;
        achui::Runtime* r = screens.open(path);
        if (!r) r = screens.openText(path, kPlainMenu);
        if (r && page > 0) r->setParameter("page", static_cast<f32>(page));
    }
    void GameScreens::closeMenu() { (void)screens.close(m_session.project.menu.empty() ? std::string("GameMenu") : m_session.project.menu); }

    void GameScreens::act(const std::string& action)
    {
        const usize colon = action.find(':');
        const std::string what = action.substr(0, colon), rest = colon == std::string::npos ? std::string() : action.substr(colon + 1);
        if (what == "quit") m_session.requestQuit();
        else if (what == "restart") m_session.requestRestart();
        else if (what == "level") m_session.requestLevel(rest);
        else if (what == "load") m_session.requestLoad(rest);
        else if (what == "save") m_session.requestSave(rest, std::filesystem::path(m_session.level()).stem().string(), ecs::kNullEntity);
        else if (what == "open") (void)screens.open(rest);
        else if (what == "close") (void)screens.close(rest);
        else if (what == "standardKeys")
        {
            m_session.controls = m_session.project.input;
            m_controlsDirty = true;
            m_note.clear();
            listControls();
        }
        else if (what == "rebind")  // action way key|pad
        {
            const usize b = rest.rfind(' '), a = b == std::string::npos ? b : rest.rfind(' ', b - 1);
            if (a == std::string::npos || !m_session.controls.find(rest.substr(0, a))) { ACH_LOG_WARN("Interface", "'{}' cannot be done; it is rebind:Action 0 key.", action); return; }
            m_waiting = { rest.substr(0, a), static_cast<usize>(std::clamp(std::atoi(rest.c_str() + a), 0, 3)), rest.substr(b + 1) == "pad", false };
            m_note.clear();
            listControls();
        }
        else if (what == "stick")
        {
            const platform::InputAction* old = m_session.controls.find(rest);
            if (!old) return;
            platform::InputAction a = *old;
            a.padStick = a.padStick == "left" ? "right" : "left";
            (void)m_session.controls.set(std::move(a));
            m_controlsDirty = true;
            listControls();
        }
        else if (what == "answer") m_session.story().choose(std::atoi(rest.c_str()));  // T24.3
        else if (what == "next") m_session.story().next();
        else if (what == "skip") { if (m_session.story().canSkip()) m_session.story().stopCutscene(); }
        else if (what == "film") (void)playFilm(rest);  // T26.9
        else if (what == "message")  // Entity.name or Entity.name(value)
        {
            const usize open = rest.find('('), dot = rest.rfind('.', open);
            const ecs::EntityId to = m_systems && dot != std::string::npos ? m_systems->scene.findByName(rest.substr(0, dot)) : ecs::kNullEntity;
            if (!m_systems || !m_systems->scene.isValid(to)) { ACH_LOG_WARN("Interface", "'{}' reaches nobody; it is message:Entity.name or message:Entity.name(value).", action); return; }
            const std::string name = rest.substr(dot + 1, open == std::string::npos ? open : open - dot - 1);
            const entity::MessageType type = m_systems->entities.declareMessage(name);
            if (open == std::string::npos) { m_systems->entities.send(ecs::kNullEntity, to, type); return; }
            const std::string value = rest.substr(open + 1, rest.rfind(')') - open - 1);
            char* end = nullptr;
            const f64 n = std::strtod(value.c_str(), &end);
            if (!value.empty() && end == value.c_str() + value.size()) m_systems->entities.send(ecs::kNullEntity, to, type, { static_cast<f32>(n) });
            else m_systems->entities.send(ecs::kNullEntity, to, type, { value });
        }
        else ACH_LOG_WARN("Interface", "There is no action '{}'.", action);
    }

    // ---- T26.9: films -----------------------------------------------------------------------------------------------------
    bool GameScreens::playFilm(const std::string& path, bool canSkip)
    {
        if (!live || !render::isFilmFile(path)) { ACH_LOG_WARN("Film", "'{}' is no film that can be played here.", path); return false; }
        if (m_films.empty()) { live->language = texts().code(); (void)live->playFilm(path); m_skipHeld = true; }
        m_films.push_back({ path, canSkip });
        return true;
    }

    void GameScreens::stopFilm()
    {
        if (m_films.empty()) return;
        m_films.clear();
        if (live) live->stopFilm();
    }

    void GameScreens::stepFilm(const platform::InputState* in)
    {
        if (m_films.empty()) return;
        using P = platform::Gamepad;
        bool over = !live || !live->filmPlaying();
        if (in)
        {
            const bool down = in->keyDown[VK_ESCAPE] || in->keyDown[VK_SPACE] || in->keyDown[VK_RETURN] || (in->pad.down & (P::A | P::B | P::Start)) != 0;
            if (down && !m_skipHeld && m_films.front().canSkip) over = true;  // the key that led to it is not meant for it
            m_skipHeld = down;
            m_escape = in->keyDown[VK_ESCAPE];
        }
        if (!over) return;
        m_films.erase(m_films.begin());
        if (!live) { m_films.clear(); return; }
        if (m_films.empty()) live->stopFilm();
        else (void)live->playFilm(m_films.front().path);
    }

    void GameScreens::update(const Frame& f)
    {
        const auto t0 = std::chrono::steady_clock::now();
        m_where = f;
        const platform::InputState* in = f.input;
        stepFilm(in);  // T26.9
        if (showsFilm()) in = nullptr;
        const bool escape = in && in->keyPressed[VK_ESCAPE] && !m_escape;  // a key that is held is pressed again and again
        if (in) m_escape = in->keyDown[VK_ESCAPE];
        if (in && waitsForKey()) { takeKey(*in); in = nullptr; }  // Esc is not for the menu then
        else if (in && m_session.story().inCutscene() && !screens.takesInput())  // T24.3: the menu waits until it is over
        {
            if ((in->named("Menu", true) || escape) && f.dt > 0) act("skip");
        }
        else if (in)
        {
            const bool menu = in->named("Menu", true) && !in->keyPressed[VK_ESCAPE];
            if (screens.takesInput()) { if (menu) closeMenu(); }
            else if (menu || (escape && f.escapeOpensMenu)) openMenu();
            // T26.15: a game that shows its map in another way takes the action "Map" out of its list, or has no Map.achui
            if (in->named("Map", true) && f.dt > 0)
            {
                if (const achui::Runtime* open = screens.find("Map"); open && open->isOpen()) (void)screens.close("Map");
                else if (screens.host.scene && screens.host.assets && !screens.takesInput() && screens.host.scene->isValid(world::mapAt(*screens.host.scene, f.camera.position)) &&
                         screens.host.assets->script(content::AssetDatabase::idFromPath(achui::interfacePath("Map")))) (void)screens.open("Map");
            }
        }
        achui::Host& h = screens.host;
        h.title  = m_session.project.name;
        h.camera = f.camera;
        h.more   = f.more;
        h.time   = h.scene ? h.scene->playTime() : h.time + f.dt;
        if (f.dt > 0) h.fps = h.fps + (1.0f / f.dt - h.fps) * (std::min)(1.0f, f.dt * 4.0f);
        m_gpuMs = m_gpuMs > 0 ? m_gpuMs + (f.gpuMs - m_gpuMs) * 0.05f : f.gpuMs;
        const bool active = screens.takesInput();
        showSubtitles(f.dt);
        if (const u32 now = texts().revision(); std::exchange(m_language, now) != now && active) { listControls(); listSaves(); }
        if (active)
        {
            if (!m_active) { m_note.clear(); listControls(); listSaves(); }
            else if (m_savedSeen != m_session.saved()) listSaves();
            showSettings(settings);
        }
        else if (m_active) m_trouble.clear();
        m_active = active;
        if (!m_session.trouble.text.empty())  // T26.14: a save that could not be loaded says why, also one of a quick key
        {
            m_trouble = tr(m_session.trouble.text);
            if (const usize at = m_trouble.find("{}"); at != std::string::npos) m_trouble.replace(at, 2, m_session.trouble.what);
            m_session.trouble = {};
            if (!active) openMenu(2);
            showSettings(settings);
        }
        screens.resize(f.width, f.height, f.dpiScale);
        screens.setOrigin(f.x, f.y);
        if (!std::exchange(m_warm, true) && h.assets)  // the menu's letters are made with the level, not when the player wants it
        {
            achui::Host nobody;
            nobody.assets = h.assets;
            achui::Runtime menu;
            menu.setHost(&nobody);
            std::string error;
            if (menu.load(*h.assets, achui::interfacePath(m_session.project.menu.empty() ? "GameMenu" : m_session.project.menu), error))
            {
                menu.resize(f.width, f.height, f.dpiScale);
                menu.update(nullptr, 0.0f, *m_fonts);
            }
        }
        screens.update(in, f.dt, *m_fonts);
        m_holds = m_session.story().inCutscene();
        if (in)  // T24.3: whatever a player would press leads to the next line; once for each time it goes down
        {
            const bool down = in->named("Interact", false) || in->named("Attack", false) || in->named("Jump", false) || in->mouseDown[0] || in->keyDown[VK_RETURN];
            if (down && !m_reading) m_session.story().next();
            m_reading = down;
            if (const auto& talk = m_session.story().talk(); talk.choosing)  // 1 to 9
                for (usize i = 0; i < talk.answers.size() && i < 9; ++i) if (in->keyPressed['1' + i]) { m_session.story().choose(talk.answers[i].first); break; }
        }
        if (active) takeSettings();
        store(!f.input || !f.input->mouseDown[0] || !screens.takesInput());
        // The first frames read files and make letters: they belong to loading.
        if (++m_frames > kFirst) m_updateMs += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    void GameScreens::draw(ui::Context& ui)
    {
        const auto t0 = std::chrono::steady_clock::now();
        if (showsFilm())  // T26.9: nothing else is seen but what is said
        {
            const ui::Rect r{ m_where.x, m_where.y, m_where.width, m_where.height };
            ui.draw().rectFilled(r, ui::rgba(0, 0, 0));
            const u64 id = live ? live->filmTexture() : 0;
            const content::TextureAsset* t = id && screens.host.assets ? screens.host.assets->texture(id) : nullptr;
            const Vec2 size = live ? live->filmSize() : Vec2{};
            if (t && size.x > 0 && size.y > 0)
            {
                const f32 fit = (std::min)(r.w / size.x, r.h / size.y), w = size.x * fit, h = size.y * fit;
                ui.draw().image({ r.x + (r.w - w) * 0.5f, r.y + (r.h - h) * 0.5f, w, h }, t->srv | ui::kMipmapped | ui::kColorPicture);
            }
            if (achui::Runtime* lines = screens.find("Subtitles")) lines->draw(ui);
        }
        else screens.draw(ui);
        if (m_frames > kFirst) m_drawMs += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    std::string GameScreens::report() const
    {
        const f64 n = m_frames > kFirst ? static_cast<f64>(m_frames - kFirst) : 1.0;
        const achui::Screens::Totals t = screens.totals();
        return std::format("Interface: {} open, {} widgets, {} bindings, {} font sizes | CPU {:.4f} ms update, {:.4f} ms drawing on average", screens.size(), t.widgets, t.bindings, m_fonts->sizes(), m_updateMs / n, m_drawMs / n);
    }
}
