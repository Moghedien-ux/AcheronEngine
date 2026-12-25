#include <Acheron/Game/GameSession.h>
#include <Acheron/Net/NetGame.h>
#include <Acheron/Game/GameScreens.h>
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/Garment.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Render/LivePictures.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Script/ScriptRuntime.h>
#include <Acheron/Story/Story.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/WorldMap.h>
#include <chrono>
#include <ctime>
#include <format>

namespace acheron::game
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        f64 since(Clock::time_point t) { return std::chrono::duration<f64, std::milli>(Clock::now() - t).count(); }
    }

    GameSession::GameSession(const GameSystems& systems) : m_s(systems), m_ui(std::make_unique<GameScreens>(*this)), m_story(std::make_unique<story::StorySystem>()), m_stream(m_s) {}
    GameSession::~GameSession() { finishSaving(); }

    bool GameSession::showScreen(const std::string& name) { return m_ui->screens.open(name) != nullptr; }
    void GameSession::hideScreen(const std::string& name) { (void)m_ui->screens.close(name); }
    bool GameSession::isScreenOpen(const std::string& name) { const achui::Runtime* r = m_ui->screens.find(name); return r && r->isOpen(); }
    bool GameSession::playScreen(const std::string& name, const std::string& animation) { achui::Runtime* r = m_ui->screens.find(name); return r && r->play(animation); }
    bool GameSession::setScreenValue(const std::string& name, const std::string& parameter, FactValue value)
    {
        achui::Runtime* r = m_ui->screens.find(name);
        if (r) r->setParameter(parameter, std::move(value));
        return r != nullptr;
    }
    void GameSession::setLanguage(const std::string& code) { m_ui->chooseLanguage(code); }
    void GameSession::subtitle(const std::string& text, f32 seconds, const std::string& speaker) { m_ui->subtitle(text, seconds, speaker); }
    bool GameSession::playFilm(const std::string& path, bool canSkip) { return m_ui->playFilm(path, canSkip); }
    void GameSession::stopFilm() { m_ui->stopFilm(); }
    bool GameSession::filmPlaying(ecs::EntityId screen) { return screen == ecs::kNullEntity ? m_ui->showsFilm() : m_ui->live && m_ui->live->screenPlaying(m_s.scene, screen); }
    void GameSession::setScreenList(const std::string& list, std::vector<ScreenRow> rows)
    {
        std::vector<achui::Row> all;
        for (ScreenRow& r : rows) all.push_back({ std::move(r) });
        m_ui->screens.host.setList(list, std::move(all));
    }

    std::shared_ptr<const GameSession::Base> GameSession::baseOf(const JsonValue* document) const
    {
        ACH_PROFILE_SCOPE("Levels: cut into cells");
        auto out = std::make_shared<Base>();
        if (document && (*document)["cells"].isArray())  // they lie in the package
        {
            for (const JsonValue& c : (*document)["cells"].asArray()) out->cells.push_back({ c[0].asInt(), c[1].asInt(), nullptr });
            out->document = std::make_shared<const JsonValue>(m_s.scene.serializeDocument(&m_s.assets.resolver(), &m_s.jobs));
            return out;
        }
        world::LevelPieces cut = world::cutLevel(m_s.scene, m_s.assets, world::CutFor::Play, &m_s.jobs);
        cut.document.erase("cells");
        out->document = std::make_shared<const JsonValue>(std::move(cut.document));
        out->cells    = std::move(cut.cells);
        return out;
    }

    void GameSession::begin(std::string level, const JsonValue* document)
    {
        m_requests.clear();
        m_left.clear();
        m_playTime = 0.0;
        m_quit     = false;
        m_level = m_firstLevel = std::move(level);
        m_base = m_firstBase = baseOf(document);
        m_firstTerrains.clear();
        m_s.entities.facts.declare(project.facts);
        m_s.entities.facts.restart();
        m_s.entities.game = this;
        m_running = true;
        startPlaying(nullptr, !document);
        if (network) network->levelOpened(true);
    }

    // ---- a game on several computers (T25.8) ------------------------------------------------------------------------------
    void GameSession::requestHost() { if (network) network->askHost(); }
    void GameSession::requestJoin(std::string address) { if (network) network->askJoin(std::move(address)); }
    void GameSession::requestLeave() { if (network) network->askLeave(); }
    void GameSession::searchGames() { if (network) network->search(network->defaults.port); }
    std::vector<GameSession::ScreenRow> GameSession::foundGames() const
    {
        std::vector<ScreenRow> out;
        if (network)
            for (const net::FoundGame& g : network->found())
                out.push_back({ { "address", g.address.text() }, { "name", g.name }, { "level", std::filesystem::path(g.level).stem().string() }, { "players", static_cast<f64>(g.players) }, { "most", static_cast<f64>(g.most) }, { "ping", std::round(static_cast<f64>(g.pingMs)) } });
        return out;
    }
    std::vector<GameSession::ScreenRow> GameSession::networkPlayers() const
    {
        std::vector<ScreenRow> out;
        if (network && network->active())
            for (const net::NetPlayer& p : network->players()) out.push_back({ { "number", static_cast<f64>(p.number + 1) }, { "name", p.name }, { "ping", std::round(static_cast<f64>(p.pingMs)) } });
        return out;
    }
    // ---- add-ons (T26.14) -------------------------------------------------------------------------------------------------
    std::vector<GameSession::ScreenRow> GameSession::addOns() const
    {
        std::vector<ScreenRow> out;
        for (const AddOn& a : installed) out.push_back({ { "name", a.name }, { "level", a.levels.empty() ? std::string() : a.levels.front() } });
        return out;
    }
    std::string GameSession::missing(const SaveInfo& save) const
    {
        for (const std::string& n : save.needs) if (std::none_of(installed.begin(), installed.end(), [&](const AddOn& a) { return a.name == n; })) return n;
        return {};
    }

    std::string GameSession::networkState() const
    {
        if (!network || !network->active()) return "alone";
        if (network->role() == net::Role::Server) return "server";
        return network->stage() == net::Stage::Asking ? "asking" : network->stage() == net::Stage::Loading ? "loading" : "playing";
    }
    std::string GameSession::networkError() const { return network ? network->lastError() : std::string(); }

    void GameSession::end()
    {
        if (!m_running) return;
        finishSaving();
        m_stream.end();
        m_story->end();
        m_s.entities.story = nullptr;
        m_ui->end();
        m_s.scripts.reset();
        m_s.entities.end();
        m_s.audio.stopAll();
        m_s.physics.reset();
        m_s.entities.game = nullptr;
        m_running = false;
        m_requests.clear();
        m_left.clear();
        m_base = m_firstBase = nullptr;
        m_firstTerrains.clear();
    }

    void GameSession::startPlaying(const JsonValue* state, bool whole)
    {
        ACH_PROFILE_SCOPE("Game: start playing");
        m_s.scene.beginPlay();
        m_s.scene.setTimeScale(1.0f);
        if (state)
        {
            m_s.scene.setPlayTime((*state)["time"].asNumber());
            loadComponentState(m_s.scene, (*state)["components"]);
        }
        m_stream.begin(m_level, *m_base->document, m_base->cells, state ? &(*state)["parts"] : nullptr, whole, viewer ? &*viewer : nullptr);  // T25.4
        m_s.physics.reset();
        m_s.audio.beginPlay(m_s.scene, m_s.assets);
        m_s.scripts.beginPlay({ &m_s.scene, &m_s.assets, &m_s.audio, nullptr, 0.0 });
        m_ui->begin(m_s);  // before the logic: that may open more
        m_s.entities.audio = &m_s.audio;
        m_s.entities.story = m_story.get();
        m_story->begin(m_s.entities, m_s.scene, m_s.assets, state ? &(*state)["story"] : nullptr);
        m_s.audio.fact = [this](const std::string& condition) { return m_story->isTrue(condition); };  // T25.6
        if (state)
            if (const JsonValue& music = (*state)["music"]; music.isObject()) m_s.audio.playMusic(m_s.assets, m_s.assets.resolve(music["path"].asString(), reflect::AssetKind::Sound), music["state"].asString());
        m_s.entities.begin(m_s.scene, m_s.assets, state ? &(*state)["logic"] : nullptr);
        m_stream.started();
    }

    world::TerrainStores GameSession::firstTerrains() const { return m_level == m_firstLevel ? world::openTerrainStores(m_s.scene) : m_firstTerrains; }

    // ---- requests -------------------------------------------------------------------------------------------------------
    void GameSession::requestSave(std::string slot, std::string note, ecs::EntityId asker)
    {
        // Twice in one frame: the later one is enough, but both want to hear about it only when they are not the same.
        for (Request& r : m_requests) if (r.wish == Wish::Save && r.what == slot && r.asker == asker) { r.note = std::move(note); return; }
        m_requests.push_back({ Wish::Save, std::move(slot), std::move(note), asker });
    }
    void GameSession::requestLoad(std::string slot) { m_requests.push_back({ Wish::Load, std::move(slot), {} }); }
    void GameSession::requestLevel(std::string path) { m_requests.push_back({ Wish::Level, std::move(path), {} }); }
    void GameSession::requestRestart() { m_requests.push_back({ Wish::Restart, {}, {} }); }
    void GameSession::requestFresh(std::string path) { m_requests.push_back({ Wish::Fresh, std::move(path), {} }); }
    void GameSession::requestQuit() { m_quit = true; }

    bool GameSession::hasSave(const std::string& slot) const
    {
        SaveInfo i;
        std::string error;
        return readSave(folder, slot, i, nullptr, error);
    }

    GameSession::Result GameSession::update(f32 dt, const platform::InputState* input)
    {
        Result out;
        if (!m_running) return out;
        m_playTime += dt;
        if (input && project.playerSaves)
        {
            if (input->named("QuickSave", true)) requestSave("quick", "Quick save", ecs::kNullEntity);
            else if (input->named("QuickLoad", true)) requestLoad("quick");
        }
        if (m_writing.valid() && m_writing.wait_for(std::chrono::seconds(0)) == std::future_status::ready) written();
        // One that loads or changes the level ends the round: the ones after it were asked for in a world that is gone.
        while (!m_requests.empty())
        {
            if (m_requests.front().wish == Wish::Save && m_writing.valid()) break;  // the next frame, or later
            const Request r = std::move(m_requests.front());
            m_requests.pop_front();
            if (guest && r.wish != Wish::Fresh)  // T25.8
            {
                ACH_LOG_WARN("Game", "Only the server of a game can save, load and change the level.");
                if (r.wish == Wish::Save && m_s.scene.isValid(r.asker)) m_s.entities.send(r.asker, r.asker, m_s.entities.declareMessage("gameSaved"), { r.what, false });
                continue;
            }
            if (r.wish == Wish::Save) { save(r); continue; }
            if (r.wish == Wish::Load) out.levelOpened = load(r.what);
            else
            {
                const bool restart = r.wish == Wish::Restart || r.wish == Wish::Fresh;
                const std::string path = r.wish == Wish::Restart ? m_level : r.what;
                if (!restart && path != m_level) m_left[m_level] = shorten(*m_base->document, collect());
                const auto left = m_left.find(path);
                out.levelOpened = openLevel(path, restart || left == m_left.end() ? nullptr : &left->second);
            }
            if (out.levelOpened) { std::erase_if(m_requests, [](const Request& q) { return q.wish != Wish::Load; }); break; }
        }
        m_stream.update(viewer ? &*viewer : nullptr);
        if (dt > 0.0f) world::updateMaps(m_s.scene);  // T26.15
        out.quit = m_quit && !m_writing.valid() && m_requests.empty();
        return out;
    }

    // ---- levels ---------------------------------------------------------------------------------------------------------
    bool GameSession::openLevel(const std::string& path, const JsonValue* state)
    {
        std::shared_ptr<const Base> base = path == m_level ? m_base : (path == m_firstLevel ? m_firstBase : nullptr);
        std::optional<JsonValue> document;
        if (!base)
        {
            if (readLevel) document = readLevel(path);
            if (!document) { ACH_LOG_WARN("Game", "There is no level '{}'.", path); return false; }
        }
        const JsonValue keep = state ? *state : JsonValue();  // `state` may be of m_left, and that may change
        if (m_level == m_firstLevel) m_firstTerrains = world::openTerrainStores(m_s.scene);
        const world::TerrainStores terrains = path == m_level ? world::openTerrainStores(m_s.scene) : (path == m_firstLevel ? m_firstTerrains : world::TerrainStores{});
        m_stream.end();
        if (path != m_level) viewer.reset();  // the camera is still in the other one
        m_story->end();
        m_s.entities.end();
        m_s.scripts.reset();
        m_s.audio.stopAll();
        const reflect::AssetResolver* resolver = &m_s.assets.resolver();
        bool whole = false;
        if (!base)
        {
            if (!m_s.scene.deserializeDocument(*document, resolver)) return false;
            base  = baseOf(&*document);  // as this version of the game writes it
            whole = !(*document)["cells"].isArray();
        }
        if (state && !keep["scene"].isNull()) (void)m_s.scene.deserializeDocument(jsonApply(*base->document, keep["scene"]), resolver), whole = false;
        else if (!document) (void)m_s.scene.deserializeDocument(*base->document, resolver);
        content::syncSceneGarments(m_s.scene, m_s.assets);  // T23.2: restore split bodies & recipe truth on play/load save
        world::giveTerrainStores(m_s.scene, terrains);
        m_level = path;
        m_base  = std::move(base);
        m_left.erase(path);
        if (opened) opened(path, !terrains.empty());
        startPlaying(state ? &keep : nullptr, whole);
        if (network) network->levelOpened(!state);  // T25.8
        return true;
    }

    GameSession::Collected GameSession::collect()
    {
        Collected out;
        out.parts = m_stream.collect();  // first: what is half here or half gone is not afterwards
        JsonValue::Object& o = out.state;
        o["scene"]      = JsonValue(m_s.scene.serializeDocument(&m_s.assets.resolver(), &m_s.jobs));
        o["components"] = saveComponentState(m_s.scene, m_s.assets);
        o["logic"]      = m_s.entities.saveState(&m_s.jobs);
        o["story"]      = m_story->save();
        if (m_s.audio.music()) o["music"] = JsonValue(JsonValue::Object{ { "path", m_s.assets.pathOf(m_s.audio.music()) }, { "state", m_s.audio.musicState() } });
        o["time"]       = m_s.scene.playTime();
        return out;
    }

    JsonValue GameSession::shorten(const JsonValue& base, Collected collected)
    {
        JsonValue::Object o = std::move(collected.state);
        {
            JsonValue::Object logic = o["logic"].asObject(), components = o["components"].asObject();
            JsonValue parts = LevelStream::statesOf(*collected.parts, logic, components);
            o["logic"]      = JsonValue(std::move(logic));
            o["components"] = JsonValue(std::move(components));
            if (parts.size() > 0) o["parts"] = std::move(parts);
        }
        if (std::optional<JsonValue> d = jsonDifference(base, o["scene"])) o["scene"] = std::move(*d);
        else o.erase("scene");
        return JsonValue(std::move(o));
    }

    // ---- saves ----------------------------------------------------------------------------------------------------------
    void GameSession::save(const Request& r)
    {
        const std::string reason = !validSlot(r.what) ? std::format("'{}' cannot be the name of a save: letters, digits, - and _", r.what) : (cannotSave ? cannotSave() : std::string());
        if (!reason.empty())
        {
            ACH_LOG_WARN("Game", "Not saved: {}", reason);
            if (m_s.scene.isValid(r.asker)) m_s.entities.send(r.asker, r.asker, m_s.entities.declareMessage("gameSaved"), { r.what, false });
            return;
        }
        const auto t0 = Clock::now();
        SaveInfo info;
        info.slot        = r.what;
        info.project     = project.name;
        info.level       = m_level;
        info.note        = r.note;
        info.savedAt     = static_cast<i64>(std::time(nullptr));
        info.playTime    = m_playTime;
        info.gameVersion = project.version;
        for (const AddOn& a : installed)
            if (std::any_of(a.levels.begin(), a.levels.end(), [&](const std::string& l) { return l == m_level || m_left.contains(l); })) info.needs.push_back(a.name);
        JsonValue::Object body, levels;
        body["level"] = m_level;
        body["facts"] = m_s.entities.facts.save();
        for (const auto& [path, state] : m_left) levels[path] = state;
        auto now = std::make_shared<Collected>(collect());
        m_times.collectMs = since(t0);
        m_written = r;
        m_writing = m_s.jobs.enqueue([base = m_base->document, now = std::move(now), info, body = std::move(body), levels = std::move(levels), folder = folder]() mutable {
            const auto t1 = Clock::now();
            Written w;
            levels[info.level] = shorten(*base, std::move(*now));
            now.reset();
            body["levels"] = JsonValue(std::move(levels));
            w.ok = writeSave(folder, info, JsonValue(std::move(body)), w.error, &w.bytes);
            w.ms = since(t1);
            return w;
        });
    }

    void GameSession::written()
    {
        Written w;
        try { w = m_writing.get(); }
        catch (const std::exception& e) { w.error = e.what(); }
        m_times.writeMs = w.ms;
        m_times.bytes   = w.bytes;
        if (w.ok)
        {
            ++m_saved;
            ACH_LOG_INFO("Game", "Saved '{}': {:.1f} KiB, {:.2f} ms of the frame, {:.2f} ms in the background.", m_written.what, w.bytes / 1024.0, m_times.collectMs, w.ms);
        }
        else ACH_LOG_WARN("Game", "'{}' was not saved: {}", m_written.what, w.error);
        if (m_running && m_s.scene.isValid(m_written.asker)) m_s.entities.send(m_written.asker, m_written.asker, m_s.entities.declareMessage("gameSaved"), { m_written.what, w.ok });
    }

    void GameSession::finishSaving() { if (m_writing.valid()) written(); }

    bool GameSession::load(const std::string& slot)
    {
        finishSaving();
        const auto t0 = Clock::now();
        SaveInfo info;
        JsonValue body;
        std::string error;
        trouble = {};
        if (!readSave(folder, slot, info, &body, error))
        {
            ACH_LOG_WARN("Game", "'{}' cannot be loaded: {}", slot, error);
            trouble = { "This game cannot be loaded: {}", error };
            return false;
        }
        const std::string level = body["level"].asString();
        if (const std::string need = missing(info); !need.empty())  // T26.14
        {
            ACH_LOG_WARN("Game", "'{}' needs the add-on '{}', which is not there.", slot, need);
            trouble = { "This saved game needs the add-on \"{}\". Put it back, or load another one.", need };
            return false;
        }
        const std::map<std::string, JsonValue> before = std::move(m_left);
        m_left.clear();
        for (const auto& [path, state] : body["levels"].asObject()) m_left[path] = state;
        const JsonValue facts = m_s.entities.facts.save();
        m_s.entities.facts.load(body["facts"]);  // before the level: its logic may look at them when it starts
        const auto state = m_left.find(level);
        if (!openLevel(level, state == m_left.end() ? nullptr : &state->second))
        {
            m_left = before;
            m_s.entities.facts.load(facts);
            trouble = { "This saved game is in a level that is not there any more: {}", std::filesystem::path(level).stem().string() };
            return false;
        }
        m_playTime = info.playTime;
        ++m_loaded;
        m_times.loadMs = since(t0);
        m_s.entities.send(ecs::kNullEntity, ecs::kNullEntity, m_s.entities.declareMessage("gameLoaded"), { slot, static_cast<i32>(info.gameVersion) });
        ACH_LOG_INFO("Game", "Loaded '{}' in {:.1f} ms: {}, {} entities.", slot, m_times.loadMs, level, m_s.scene.entityCount());
        return true;
    }
}
