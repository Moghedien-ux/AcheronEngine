#include <Acheron/Game/LevelStream.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/Garment.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Game/SaveGame.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::game
{
    using namespace world;
    using reflect::uuidOf;
    using reflect::uuidText;

    namespace
    {
        using Clock = std::chrono::steady_clock;
        f64 since(Clock::time_point t) { return std::chrono::duration<f64, std::milli>(Clock::now() - t).count(); }
        constexpr u32 kReadsAtOnce = 4;

        u64 keyOf(i32 x, i32 z) noexcept { return uuidInPart((static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u32>(z), 0xCE11ull); }

        void gather(const Scene& scene, EntityId e, std::vector<EntityId>& out)
        {
            out.push_back(e);
            for (const EntityId c : scene.childrenOf(e)) if (scene.isValid(c)) gather(scene, c, out);
        }

        std::shared_ptr<const JsonValue> shared(JsonValue v) { return std::make_shared<const JsonValue>(std::move(v)); }
        std::shared_ptr<const JsonValue> inside(const std::shared_ptr<const JsonValue>& of, std::string_view key) { return { of, &(*of)[key] }; }

        // The same lists of several into one.
        void append(JsonValue::Object& to, const JsonValue& from, const char* key)
        {
            if (from[key].size() == 0) return;
            JsonValue::Array a = to.contains(key) ? to[key].asArray() : JsonValue::Array{};
            for (const JsonValue& v : from[key].asArray()) a.push_back(v);
            to[key] = JsonValue(std::move(a));
        }
        void mergeLogic(JsonValue::Object& to, const JsonValue& from)
        {
            JsonValue::Object entities = to["entities"].asObject();
            for (const auto& [k, v] : from["entities"].asObject()) entities[k] = v;
            to["entities"] = JsonValue(std::move(entities));
            for (const char* key : { "messages", "hear", "facts" }) append(to, from, key);
        }

        JsonValue closed(const JsonValue& base, JsonValue::Array roots, JsonValue::Object components, JsonValue::Object logic, JsonValue::Array pictures)
        {
            JsonValue::Object o;
            if (std::optional<JsonValue> d = jsonDifference(base["entities"], JsonValue(std::move(roots)))) o["entities"] = std::move(*d);
            o["components"] = JsonValue(std::move(components));
            o["logic"]      = JsonValue(std::move(logic));
            o["pictures"]   = JsonValue(std::move(pictures));
            return JsonValue(std::move(o));
        }
    }

    LevelStream::LevelStream(const GameSystems& systems) : m_s(systems) {}
    LevelStream::~LevelStream() { end(); }

    void LevelStream::end()
    {
        for (const auto& p : m_parts)  // they use nothing of this, but what they read may be gone soon
        {
            if (p->reading.valid()) p->reading.wait();
            if (p->closing.valid()) p->closing.wait();
        }
        m_active.clear();
        m_byKey.clear();
        m_parts.clear();
        m_waiting.clear();
        m_own.clear();
        m_sources.clear();
        m_lookedFrom.clear();
        m_cellSize = 0.0f;
        m_stats    = {};
        m_logic.clear();
        m_running = m_started = false;
    }

    LevelStream::Part& LevelStream::add(u64 key)
    {
        m_parts.push_back(std::make_unique<Part>());
        Part& p = *m_parts.back();
        p.key = key;
        m_byKey[key] = &p;
        if (const auto s = m_waiting.find(key); s != m_waiting.end())
        {
            p.state = s->second;
            for (const JsonValue& g : (*p.state)["guests"].asArray()) p.guests.push_back(shared(g));
            m_waiting.erase(s);
        }
        m_lookedFrom.clear();
        return p;
    }

    LevelStream::Part* LevelStream::cellAt(const DVec3& at, bool make)
    {
        if (m_cellSize <= 0.0f) return nullptr;
        const i32 x = cellOf(at.x, m_cellSize), z = cellOf(at.z, m_cellSize);
        const u64 key = keyOf(x, z);
        if (const auto it = m_byKey.find(key); it != m_byKey.end()) return it->second;
        if (!make) return nullptr;
        static const std::shared_ptr<const JsonValue> kEmpty = shared(JsonValue(JsonValue::Object{ { "entities", JsonValue(JsonValue::Array{}) } }));
        Part& p = add(key);
        p.cell = true;
        p.x = x; p.z = z;
        p.low  = { x * static_cast<f64>(m_cellSize), 0.0, z * static_cast<f64>(m_cellSize) };
        p.high = p.low + DVec3{ m_cellSize, 0.0, m_cellSize };
        p.memory = kEmpty;
        return &p;
    }

    void LevelStream::begin(const std::string& level, const JsonValue& base, const std::vector<LevelCell>& cells, const JsonValue* states, bool whole, const DVec3* viewer)
    {
        ACH_PROFILE_SCOPE("Levels: begin");
        end();
        m_running = true;
        m_level   = level;
        Scene& scene = m_s.scene;
        for (const JsonValue& e : base["entities"].asArray()) m_own.insert(uuidOf(e["uuid"].asString()));
        if (states) for (const auto& [key, s] : states->asObject()) m_waiting[uuidOf(key)] = shared(s);
        scene.registry().each<WorldCellsComponent>([&](EntityId e, const WorldCellsComponent& c) {
            if (m_cellSize <= 0.0f && !scene.isValid(scene.parentOf(e))) m_cellSize = (std::max)(c.cellSize, 1.0f);
        });
        if (m_cellSize > 0.0f)
        {
            const auto cell = [&](i32 x, i32 z) { return cellAt({ (x + 0.5) * m_cellSize, 0.0, (z + 0.5) * m_cellSize }, true); };
            for (const LevelCell& c : cells) cell(c.x, c.z)->memory = c.piece;
            std::vector<std::pair<i32, i32>> made;  // cells that only the player filled
            for (const auto& [key, s] : m_waiting) if (const JsonValue& c = (*s)["cell"]; c.isArray()) made.push_back({ c[0].asInt(), c[1].asInt() });
            for (const auto& [x, z] : made) (void)cell(x, z);
        }
        if (whole)
        {
            lookAround(viewer);
            std::vector<EntityId> away;
            for (const auto& p : m_parts)
            {
                if (!p->cell || !p->memory) continue;
                for (const JsonValue& v : (*p->memory)["entities"].asArray())
                {
                    const EntityId e = scene.findByUuid(uuidOf(v["uuid"].asString()));
                    if (!scene.isValid(e)) continue;
                    if (!p->wanted) { away.push_back(e); continue; }
                    scene.registry().emplace<StreamedComponent>(e).part = p->key;
                    p->roots.push_back(e);
                }
                if (!p->wanted) continue;
                p->stage    = Stage::Here;
                p->now.base = p->memory;
            }
            scene.destroyRoots(away);
        }
        bringNow(viewer);
        m_stats = {};
    }

    void LevelStream::started()
    {
        m_started = true;
        for (auto& l : m_logic) m_s.entities.arrive(std::move(l));
        m_logic.clear();
        for (const auto& p : m_parts)
            if (p->stage == Stage::Here && !p->cell && m_s.scene.isValid(p->owner)) m_s.entities.send(p->owner, p->owner, m_s.entities.declareMessage("partLoaded"), { reflect::EntityRef{ p->key } });
    }

    LevelStream::CellState LevelStream::cellState(i32 x, i32 z) const
    {
        const auto it = m_byKey.find(keyOf(x, z));
        if (it == m_byKey.end()) return CellState::None;
        const Stage s = it->second->stage;
        return s == Stage::Here ? CellState::Here : s == Stage::Away ? CellState::Away : CellState::Moving;
    }

    bool LevelStream::idle() const noexcept
    {
        for (const Part* p : m_active)
            if ((p->stage != Stage::Here && p->stage != Stage::Away) || (p->wanted && !p->broken && p->stage != Stage::Here) || (!p->wanted && p->stage == Stage::Here) ||
                (p->wantedFar && p->stage == Stage::Away && !p->broken && (!p->pictures || p->nextPicture < p->pictures->size()))) return false;
        return true;
    }

    // ---- where the pieces are and where somebody is -----------------------------------------------------------------------
    void LevelStream::findParts()
    {
        Scene& scene = m_s.scene;
        std::vector<EntityId> fresh;
        scene.registry().each<LevelPartComponent>([&](EntityId e, const LevelPartComponent& c) {
            const auto it = m_byKey.find(scene.uuid(e));
            if (it == m_byKey.end()) { if (!c.level.empty()) fresh.push_back(e); }
            else if (!(it->second->owner == e)) { it->second->owner = e; m_lookedFrom.clear(); }  // it is back
        });
        for (const EntityId e : fresh)
        {
            const LevelPartComponent& c = scene.registry().get<LevelPartComponent>(e);
            Part& p = add(scene.uuid(e));
            p.owner = e;
            EntityId top = e;
            for (EntityId q = scene.parentOf(top); scene.isValid(q); q = scene.parentOf(q)) top = q;
            if (const auto* s = scene.registry().tryGet<StreamedComponent>(top)) if (const auto in = m_byKey.find(s->part); in != m_byKey.end()) p.path = in->second->path;
            if (p.path.empty()) p.path.push_back(m_level);
            p.broken = std::find(p.path.begin(), p.path.end(), c.level) != p.path.end();
            if (p.broken) ACH_LOG_WARN("Levels", "The level '{}' is inside of itself; it is left out there.", c.level);
            p.path.push_back(c.level);
            const TransformComponent& t = scene.transform(e);
            const Vec3 x = t.world.transformVector({ 1, 0, 0 }), y = t.world.transformVector({ 0, 1, 0 }), z = t.world.transformVector({ 0, 0, 1 });
            Quat turn = t.rotation;
            for (EntityId q = scene.parentOf(e); scene.isValid(q); q = scene.parentOf(q)) turn = scene.transform(q).rotation * turn;
            p.place = { t.worldPosition, turn.normalized(), (x.length() + y.length() + z.length()) / 3.0f, p.key, c.skipSky };
            p.low = p.high = t.worldPosition;
        }
    }

    void LevelStream::lookAround(const DVec3* viewer)
    {
        Scene& scene = m_s.scene;
        ecs::Registry& reg = scene.registry();
        m_sources.clear();
        if (viewer) m_sources.push_back({ *viewer, 0.0f });
        reg.each<StreamingSourceComponent>([&](EntityId e, const StreamingSourceComponent& s) { if (s.active) m_sources.push_back({ scene.transform(e).worldPosition, s.loadRadius }); });
        reg.each<CharacterControllerComponent>([&](EntityId e, const CharacterControllerComponent& c) { if (c.enablePlayerInput || reg.has<HeroComponent>(e)) m_sources.push_back({ scene.transform(e).worldPosition, 0.0f }); });

        if (m_sources.empty())  // nobody yet: where the game will look from
            reg.each<CameraComponent>([&](EntityId e, const CameraComponent& c) { if (c.primary || m_sources.empty()) m_sources.assign(1, { scene.transform(e).worldPosition, 0.0f }); });

        bool same = !m_lookedFrom.empty() && m_sources.size() == m_lookedFrom.size() && ++m_sinceLook < 30;
        for (usize i = 0; same && i < m_sources.size(); ++i) same = m_sources[i].radius == m_lookedFrom[i].radius && (m_sources[i].at - m_lookedFrom[i].at).lengthSq() < 1.0;
        if (!same)
        {
            m_lookedFrom = m_sources;
            m_sinceLook  = 0;
            reg.each<WorldCellsComponent>([&](EntityId e, const WorldCellsComponent& c) {
                if (!scene.isValid(scene.parentOf(e))) { m_distance = c.distance; m_farDistance = c.farDistance; m_farSize = c.farSize; }
            });
            m_active.clear();
        }
        const auto look = [&](Part& p) {
            const LevelPartComponent* c = nullptr;
            if (!p.cell)
            {
                c = scene.isValid(p.owner) ? reg.tryGet<LevelPartComponent>(p.owner) : nullptr;
                if (!c) { p.wanted = p.wantedFar = false; p.away = 1e30; return; }
                p.distance = c->distance; p.farDistance = c->load == PartLoad::Logic ? 0.0f : c->farDistance;
            }
            else { p.distance = m_distance; p.farDistance = m_farDistance; }
            const bool more = p.stage != Stage::Away;  // it does not go and come at the edge
            p.away   = 1e30;
            p.wanted = p.wantedFar = false;
            for (const Source& s : m_sources)
            {
                const f64 dx = (std::max)({ p.low.x - s.at.x, 0.0, s.at.x - p.high.x }), dz = (std::max)({ p.low.z - s.at.z, 0.0, s.at.z - p.high.z });
                const f64 d = std::sqrt(dx * dx + dz * dz), reach = s.radius > 0.0f ? s.radius : p.distance;
                p.away = (std::min)(p.away, d);
                p.wanted    |= d <= (more ? reach * 1.15 + 4.0 : reach);
                p.wantedFar |= p.farDistance > 0.0f && d <= p.farDistance * (p.shown.empty() ? 1.0 : 1.05);
            }
            if (c && c->load != PartLoad::Near) p.wanted = c->load == PartLoad::Always || c->wanted;
            if (p.broken) p.wanted = p.wantedFar = false;
        };
        if (!same)
        {
            for (const auto& p : m_parts)
            {
                look(*p);
                if (p->wanted || p->wantedFar || p->stage != Stage::Away || !p->shown.empty()) m_active.push_back(p.get());
            }
            std::sort(m_active.begin(), m_active.end(), [](const Part* a, const Part* b) { return a->away != b->away ? a->away < b->away : a->key < b->key; });
        }
        else for (const auto& p : m_parts)
        {
            if (p->cell) continue;
            look(*p);
            if ((p->wanted || p->wantedFar) && std::find(m_active.begin(), m_active.end(), p.get()) == m_active.end()) m_active.push_back(p.get());
        }
    }

    // ---- coming ---------------------------------------------------------------------------------------------------------------
    LevelStream::Read LevelStream::read(const ReadJob& job)
    {
        Read out;
        std::shared_ptr<const JsonValue> document = job.memory;
        if (!document)
        {
            std::optional<JsonValue> d = job.reader ? job.reader(job.path) : std::nullopt;
            if (!d) return out;
            if (!job.cell && (*d)["cells"].isArray())  // a large world as a part of another one: all of it
            {
                JsonValue::Object all = d->asObject();
                for (const JsonValue& c : (*d)["cells"].asArray())
                    if (const std::optional<JsonValue> piece = job.reader(cellPath(job.path, c[0].asInt(), c[1].asInt()))) { append(all, *piece, "entities"); append(all, *piece, "pictures"); }
                d = JsonValue(std::move(all));
            }
            document = shared(job.cell ? std::move(*d) : placedLevel(*d, job.place));
        }
        out.base = document;
        if (const JsonValue& b = (*document)["bounds"]; b.isArray())
        {
            out.bounded = true;
            out.low  = { b[0][0].asNumber(), b[0][1].asNumber(), b[0][2].asNumber() };
            out.high = { b[1][0].asNumber(), b[1][1].asNumber(), b[1][2].asNumber() };
        }
        const JsonValue& made = (*document)["entities"];
        JsonValue now = job.state && (*job.state).contains("entities") ? jsonApply(made, (*job.state)["entities"]) : made;
        JsonValue::Array list = now.asArray();
        JsonValue::Array pictures = (job.state && (*job.state).contains("pictures") ? (*job.state)["pictures"] : (*document)["pictures"]).asArray();
        JsonValue::Object components, logic;
        if (job.state) { components = (*job.state)["components"].asObject(); logic = (*job.state)["logic"].asObject(); }
        for (const auto& g : job.guests)
        {
            list.push_back((*g)["root"]);
            for (const auto& [k, v] : (*g)["components"].asObject()) components[k] = v;
            mergeLogic(logic, (*g)["logic"]);
            if ((*g)["picture"].isObject()) pictures.push_back((*g)["picture"]);
        }
        out.entities   = shared(JsonValue(std::move(list)));
        out.pictures   = shared(JsonValue(std::move(pictures)));
        out.components = shared(JsonValue(std::move(components)));
        if (!logic.empty()) out.logic = shared(JsonValue(std::move(logic)));
        return out;
    }

    LevelStream::ReadJob LevelStream::jobOf(const Part& p) const
    {
        return { readPiece, p.memory, p.state, p.guests, p.cell ? cellPath(m_level, p.x, p.z) : p.path.back(), p.place, p.cell };
    }

    void LevelStream::startReading(Part& p)
    {
        p.stage      = Stage::Reading;
        p.guestsRead = p.guests.size();
        p.next       = 0;
        if (p.memory || readOnWorkers) { p.reading = m_s.jobs.enqueue([job = jobOf(p)] { return read(job); }); return; }
        std::promise<Read> done;
        p.reading = done.get_future();
        done.set_value(read(jobOf(p)));
    }

    void LevelStream::takeRead(Part& p)
    {
        Read r;
        try { r = p.reading.get(); }
        catch (const std::exception& e) { ACH_LOG_WARN("Levels", "'{}': {}", p.path.empty() ? m_level : p.path.back(), e.what()); }
        if (!r.base)
        {
            ACH_LOG_WARN("Levels", "'{}' cannot be read.", p.cell ? cellPath(m_level, p.x, p.z) : p.path.back());
            p.broken = true;
            p.stage  = Stage::Away;
            return;
        }
        if (p.guestsRead != p.guests.size()) { startReading(p); return; }  // somebody came meanwhile
        if (!p.cell && r.bounded) { p.low = r.low; p.high = r.high; m_lookedFrom.clear(); }
        if (!p.pictures) { p.pictures = r.pictures; p.nextPicture = 0; }
        if (!p.wanted && p.roots.empty()) { p.stage = Stage::Away; return; }  // only for its pictures
        p.now   = std::move(r);
        p.next  = 0;
        p.stage = Stage::Arriving;
        p.state = nullptr;
        p.guests.clear();
    }

    bool LevelStream::spawnNext(Part& p)
    {
        const JsonValue::Array& list = p.now.entities->asArray();
        if (p.next >= list.size()) return false;
        const JsonValue& v = list[p.next++];
        Scene& scene = m_s.scene;
        const u64 uuid = uuidOf(v["uuid"].asString());
        hidePicture(p, uuid);
        if (scene.isValid(scene.findByUuid(uuid))) { ACH_LOG_WARN("Levels", "'{}' is in the scene already.", v["name"].asString()); return true; }
        const EntityId e = scene.deserializeEntity(v, ecs::kNullEntity, &m_s.assets.resolver(), false);
        if (!scene.isValid(e)) return true;
        ecs::Registry& reg = scene.registry();
        StreamedComponent& tag = reg.has<StreamedComponent>(e) ? reg.get<StreamedComponent>(e) : reg.emplace<StreamedComponent>(e);
        tag = { p.key, true, false };
        p.roots.push_back(e);
        std::vector<EntityId> tree;
        gather(scene, e, tree);
        JsonValue::Object known;
        bool clothes = false;
        for (const EntityId x : tree)
        {
            if (p.now.components->size() > 0) if (const std::string id = uuidText(scene.uuid(x)); p.now.components->contains(id)) known[id] = (*p.now.components)[id];
            clothes |= reg.has<ClothComponent>(x);
            if (auto* a = reg.tryGet<AudioSourceComponent>(x)) a->playing = a->playOnStart && (m_s.assets.sound(a->sound.id) || m_s.assets.audioClip(a->clip.id));
        }
        if (!known.empty()) loadComponentState(scene, JsonValue(std::move(known)));
        if (clothes) content::syncSceneGarments(scene, m_s.assets, e);
        scene.updateTree(e);
        return true;
    }

    void LevelStream::arrived(Part& p)
    {
        Scene& scene = m_s.scene;
        for (const EntityId e : p.roots) if (scene.isValid(e)) if (auto* t = scene.registry().tryGet<StreamedComponent>(e)) t->arriving = false;
        if (p.now.logic && !m_started) m_logic.push_back(p.now.logic);
        else if (p.now.logic) m_s.entities.arrive(p.now.logic);
        p.now.entities = p.now.components = p.now.logic = nullptr;
        hidePictures(p);
        p.pictures = nullptr;  // they are made again when it goes
        p.stage    = Stage::Here;
        scene.touch();         // its logic starts
        ++m_stats.arrived;
        if (!p.cell && scene.isValid(p.owner))
        {
            scene.registry().get<LevelPartComponent>(p.owner).here = true;
            if (m_started) m_s.entities.send(p.owner, p.owner, m_s.entities.declareMessage("partLoaded"), { reflect::EntityRef{ p.key } });
        }
    }

    void LevelStream::completeNow(Part& p)
    {
        if (p.stage == Stage::Leaving) leaveNow(p);
        if (p.stage == Stage::Closing) finishClosing(p);
        while (p.stage == Stage::Away || p.stage == Stage::Reading)
        {
            if (p.broken) return;
            if (p.stage == Stage::Away) startReading(p);
            takeRead(p);
        }
        if (p.stage != Stage::Arriving) return;
        while (spawnNext(p)) {}
        arrived(p);
    }

    void LevelStream::bringNow(const DVec3* viewer)
    {
        for (u32 round = 0; round < 8; ++round)  // parts in parts
        {
            findParts();
            m_lookedFrom.clear();
            lookAround(viewer);
            std::vector<Part*> todo;
            for (Part* p : m_active) if (p->wanted && !p->broken && p->stage == Stage::Away) { startReading(*p); todo.push_back(p); }
            if (todo.empty()) return;
            for (Part* p : todo) completeNow(*p);
        }
    }

    // ---- pictures ------------------------------------------------------------------------------------------------------------
    void LevelStream::show(Part& p, const JsonValue& picture)
    {
        if (picture["size"].asNumber() < (p.cell ? m_farSize : 3.0f)) return;
        const EntityId e = m_s.scene.deserializeEntity(picture["entity"], ecs::kNullEntity, &m_s.assets.resolver(), false);
        if (!m_s.scene.isValid(e)) return;
        m_s.scene.registry().emplace<StreamedComponent>(e) = { p.key, false, true };
        m_s.scene.updateTree(e);
        p.shown.emplace_back(uuidOf(picture["of"].asString()), e);
    }

    bool LevelStream::showNext(Part& p)
    {
        if (!p.pictures || p.nextPicture >= p.pictures->size()) return false;
        show(p, (*p.pictures)[p.nextPicture++]);
        return true;
    }

    void LevelStream::hidePicture(Part& p, u64 of)
    {
        for (usize i = 0; i < p.shown.size(); ++i)
        {
            if (p.shown[i].first != of) continue;
            m_s.scene.destroyEntity(p.shown[i].second);
            p.shown[i] = p.shown.back();
            p.shown.pop_back();
            return;
        }
    }

    void LevelStream::hidePictures(Part& p)
    {
        for (const auto& [of, e] : p.shown) m_s.scene.destroyEntity(e);
        p.shown.clear();
        p.nextPicture = 0;
    }

    // ---- going ---------------------------------------------------------------------------------------------------------------
    void LevelStream::dropLoose(Part& p)
    {
        Scene& scene = m_s.scene;
        std::erase_if(p.roots, [&](EntityId e) {
            if (!scene.isValid(e)) return true;
            if (!scene.isValid(scene.parentOf(e))) return false;
            scene.registry().remove<StreamedComponent>(e);  // somebody carries it
            return true;
        });
    }

    void LevelStream::startLeaving(Part& p)
    {
        Scene& scene = m_s.scene;
        p.stage = Stage::Leaving;
        p.left.clear(); p.leftPictures.clear(); p.messages.clear(); p.hear.clear(); p.facts.clear();
        p.components.clear(); p.logic.clear();
        hidePictures(p);
        dropLoose(p);
        if (!p.cell && scene.isValid(p.owner)) scene.registry().get<LevelPartComponent>(p.owner).here = false;
        if (!p.cell) return;
        // Things that were made here while the game ran go with the cell.
        for (const EntityId e : scene.roots())
        {
            const ecs::Registry& r = scene.registry();
            if (r.has<StreamedComponent>(e) || r.has<PieceComponent>(e) || !(r.has<MeshRendererComponent>(e) || r.has<RigidBodyComponent>(e))) continue;
            const DVec3 at = r.get<TransformComponent>(e).position;
            if (cellOf(at.x, m_cellSize) != p.x || cellOf(at.z, m_cellSize) != p.z || m_own.contains(scene.uuid(e)) || staysLoaded(scene, m_s.assets, e, m_cellSize)) continue;
            scene.registry().emplace<StreamedComponent>(e).part = p.key;
            p.roots.push_back(e);
        }
    }

    bool LevelStream::leaveNext(Part& p)
    {
        Scene& scene = m_s.scene;
        ecs::Registry& reg = scene.registry();
        while (!p.roots.empty() && !scene.isValid(p.roots.back())) p.roots.pop_back();
        if (p.roots.empty()) return false;
        const EntityId e = p.roots.back();
        p.roots.pop_back();
        std::vector<EntityId> tree;
        gather(scene, e, tree);
        for (const EntityId x : tree)
            if (reg.has<LevelPartComponent>(x)) if (const auto it = m_byKey.find(scene.uuid(x)); it != m_byKey.end()) leaveNow(*it->second);

        // Whose is it now?
        const DVec3 at = scene.transform(e).position;
        Part* to = cellAt(at, p.cell);
        const bool outside = !p.cell && (at.x < p.low.x - 4.0 || at.z < p.low.z - 4.0 || at.x > p.high.x + 4.0 || at.z > p.high.z + 4.0);
        bool followed = false;
        for (const Source& s : m_sources) followed |= std::hypot(at.x - s.at.x, at.z - s.at.z) <= p.distance;
        if (!p.cell && !(outside && followed)) to = &p;
        if (to != &p && !to) { reg.remove<StreamedComponent>(e); return true; }  // it followed somebody out of its level: it belongs to this one now
        if (to != &p && takesNow(*to))
        {
            reg.get<StreamedComponent>(e) = { to->key, to->stage != Stage::Here, false };
            to->roots.push_back(e);
            return true;
        }
        if (to != &p && !p.cell) to = &p;

        JsonValue root = scene.serializeEntity(e, &m_s.assets.resolver());
        JsonValue components = saveComponentState(scene, m_s.assets, &tree);
        std::optional<JsonValue> picture = pictureOf(scene, m_s.assets, e, to->cell ? m_farSize : 3.0f);
        JsonValue logic = m_s.entities.leave({ e });
        if (to != &p)
        {
            JsonValue::Object guest;
            guest["root"]       = std::move(root);
            guest["components"] = std::move(components);
            guest["logic"]      = std::move(logic);
            if (picture)
            {
                if (to->wantedFar && to->pictures) show(*to, *picture);
                guest["picture"] = std::move(*picture);
            }
            to->guests.push_back(shared(JsonValue(std::move(guest))));
        }
        else
        {
            p.left.push_back(std::move(root));
            for (const auto& [k, v] : components.asObject()) p.components[k] = v;
            for (const auto& [k, v] : logic["entities"].asObject()) p.logic[k] = v;
            for (const JsonValue& v : logic["messages"].asArray()) p.messages.push_back(v);
            for (const JsonValue& v : logic["hear"].asArray()) p.hear.push_back(v);
            for (const JsonValue& v : logic["facts"].asArray()) p.facts.push_back(v);
            if (picture)
            {
                if (p.wantedFar) show(p, *picture);
                p.leftPictures.push_back(std::move(*picture));
            }
        }
        if (scene.isValid(e)) scene.destroyEntity(e);
        return true;
    }

    void LevelStream::left(Part& p)
    {
        // In the order they came; a list in another order would be a difference.
        std::reverse(p.left.begin(), p.left.end());
        if (p.shown.size() != p.leftPictures.size()) hidePictures(p);
        p.nextPicture = p.shown.size();
        p.pictures    = shared(JsonValue(p.leftPictures));
        JsonValue::Object logic;
        logic["entities"] = JsonValue(std::move(p.logic));
        if (!p.messages.empty()) logic["messages"] = JsonValue(std::move(p.messages));
        if (!p.hear.empty()) logic["hear"] = JsonValue(std::move(p.hear));
        if (!p.facts.empty()) logic["facts"] = JsonValue(std::move(p.facts));
        p.closing = m_s.jobs.enqueue([base = p.now.base, roots = std::move(p.left), components = std::move(p.components), logic = std::move(logic), pictures = std::move(p.leftPictures)]() mutable {
            return shared(closed(*base, std::move(roots), std::move(components), std::move(logic), std::move(pictures)));
        });
        p.left.clear(); p.leftPictures.clear(); p.messages.clear(); p.hear.clear(); p.facts.clear(); p.components.clear(); p.logic.clear();
        p.now   = {};
        p.stage = Stage::Closing;
        ++m_stats.left;
    }

    void LevelStream::leaveNow(Part& p)
    {
        while (p.stage == Stage::Reading) takeRead(p);
        if (p.stage == Stage::Arriving) { while (spawnNext(p)) {} arrived(p); }
        if (p.stage == Stage::Here) startLeaving(p);
        if (p.stage != Stage::Leaving) return;
        while (leaveNext(p)) {}
        left(p);
    }

    void LevelStream::finishClosing(Part& p)
    {
        p.state = p.closing.get();
        p.stage = Stage::Away;
    }

    // ---- each frame -----------------------------------------------------------------------------------------------------------
    void LevelStream::update(const DVec3* viewer)
    {
        if (!m_running) return;
        const auto t0 = Clock::now();
        findParts();
        if (m_parts.empty()) return;
        lookAround(viewer);
        const auto ready = [](const auto& f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
        u32 reading = 0;
        bool waited = false;
        for (usize i = 0; i < m_active.size(); ++i)  // nearest first; the list does not change in here
        {
            Part& p = *m_active[i];
            if (p.stage == Stage::Closing && ready(p.closing)) finishClosing(p);
            if (p.stage == Stage::Reading && ready(p.reading)) takeRead(p);
            if (p.stage == Stage::Here && !p.wanted) startLeaving(p);
            const bool byPlace = p.cell || (m_s.scene.isValid(p.owner) && m_s.scene.registry().get<LevelPartComponent>(p.owner).load == PartLoad::Near);
            if (p.wanted && byPlace && p.away <= 0.0 && p.stage != Stage::Here && !p.broken && (p.cell || p.high.x > p.low.x)) { completeNow(p); ++m_stats.atOnce; waited = true; }
            if (p.stage == Stage::Away && !p.broken && reading < kReadsAtOnce && (p.wanted || (p.wantedFar && !p.pictures))) startReading(p);
            reading += p.stage == Stage::Reading;
            if (!p.wantedFar && !p.shown.empty() && p.stage != Stage::Leaving) hidePictures(p);
        }
        // What comes, then what goes, but always some of what goes. Pictures last.
        const auto time = [&] { return since(t0) < budgetMs; };
        bool first = true;
        for (usize i = 0; i < m_active.size(); ++i)
        {
            Part& p = *m_active[i];
            if (p.stage != Stage::Arriving) continue;
            bool more = true;
            while ((first || time()) && (more = spawnNext(p))) first = false;
            if (!more) arrived(p);
            else break;
        }
        first = true;
        for (usize i = m_active.size(); i-- > 0;)
        {
            Part& p = *m_active[i];
            if (p.stage != Stage::Leaving) continue;
            bool more = true;
            while ((first || time()) && (more = leaveNext(p))) first = false;
            if (!more) left(p);
            else break;
        }
        for (usize i = 0; i < m_active.size() && time(); ++i)
        {
            Part& p = *m_active[i];
            if (p.wantedFar && (p.stage == Stage::Away || p.stage == Stage::Reading)) while (time() && showNext(p)) {}
        }

        m_stats.parts = static_cast<u32>(m_parts.size());
        m_stats.here = m_stats.entities = m_stats.pictures = 0;
        m_stats.reading = reading;
        for (const Part* p : m_active) { m_stats.here += p->stage == Stage::Here; m_stats.entities += static_cast<u32>(p->roots.size()); m_stats.pictures += static_cast<u32>(p->shown.size()); }
        m_stats.ms = since(t0);
        if (!waited) m_stats.mostMs = (std::max)(m_stats.mostMs, m_stats.ms);
    }

    // ---- saving ----------------------------------------------------------------------------------------------------------------
    struct LevelStream::Collected
    {
        struct One
        {
            u64 key{ 0 };
            bool here{ false }, cell{ false };
            i32 x{ 0 }, z{ 0 };
            std::shared_ptr<const JsonValue> base, state;
            std::vector<std::shared_ptr<const JsonValue>> guests;
            std::vector<EntityId> entities;
            std::vector<JsonValue> roots, pictures;
            std::vector<std::vector<std::string>> uuids;
        };
        std::vector<One> parts;
        std::unordered_map<u64, std::shared_ptr<const JsonValue>> waiting;
    };

    void LevelStream::settle()
    {
        for (usize i = 0; i < m_parts.size(); ++i)
        {
            Part& p = *m_parts[i];
            if (p.stage == Stage::Reading && !p.roots.empty()) completeNow(p);  // something moved in
            if (p.stage == Stage::Arriving) { while (spawnNext(p)) {} arrived(p); }
            if (p.stage == Stage::Leaving) { while (leaveNext(p)) {} left(p); }
        }
        for (const auto& p : m_parts)
        {
            if (p->stage == Stage::Closing) finishClosing(*p);
            if (p->stage == Stage::Here) dropLoose(*p);
        }
    }

    std::shared_ptr<LevelStream::Collected> LevelStream::collect()
    {
        auto out = std::make_shared<Collected>();
        if (!m_running || (m_parts.empty() && m_waiting.empty())) return out;
        settle();
        out->waiting = m_waiting;
        for (const auto& p : m_parts)
        {
            const bool here = p->stage == Stage::Here;
            if (!here && !p->state && p->guests.empty()) continue;
            Collected::One& o = out->parts.emplace_back();
            o.key = p->key; o.here = here; o.cell = p->cell; o.x = p->x; o.z = p->z;
            if (!here) { o.state = p->state; o.guests = p->guests; continue; }
            o.base     = p->now.base;
            o.entities = p->roots;
            o.roots.resize(p->roots.size()); o.pictures.resize(p->roots.size()); o.uuids.resize(p->roots.size());
        }
        struct Item { Collected::One* part; usize i; };
        std::vector<Item> items;
        for (Collected::One& o : out->parts) for (usize i = 0; i < o.entities.size(); ++i) items.push_back({ &o, i });
        const Scene& scene = m_s.scene;
        m_s.jobs.parallelFor(items.size(), 32, [&](usize begin, usize end) {
            for (usize k = begin; k < end; ++k)
            {
                auto& [o, i] = items[k];
                const EntityId e = o->entities[i];
                o->roots[i] = scene.serializeEntity(e, &m_s.assets.resolver());
                if (std::optional<JsonValue> p = pictureOf(scene, m_s.assets, e, o->cell ? m_farSize : 3.0f)) o->pictures[i] = std::move(*p);
                std::vector<EntityId> tree;
                gather(scene, e, tree);
                for (const EntityId x : tree) o->uuids[i].push_back(uuidText(scene.uuid(x)));
            }
        });
        return out;
    }

    JsonValue LevelStream::statesOf(const Collected& c, JsonValue::Object& logic, JsonValue::Object& components)
    {
        JsonValue::Object out;
        for (const auto& [key, s] : c.waiting) out[uuidText(key)] = *s;
        std::unordered_map<std::string_view, usize> of;
        for (usize i = 0; i < c.parts.size(); ++i) for (const auto& l : c.parts[i].uuids) for (const std::string& u : l) of[u] = i;
        std::vector<JsonValue::Object> partComponents(c.parts.size()), partLogic(c.parts.size());
        std::vector<std::map<std::string, JsonValue::Array>> lists(c.parts.size());
        if (!of.empty())
        {
            const auto split = [&](JsonValue::Object& from, std::vector<JsonValue::Object>& to) {
                for (auto it = from.begin(); it != from.end();)
                {
                    const auto part = of.find(it->first);
                    if (part == of.end()) { ++it; continue; }
                    to[part->second][it->first] = std::move(it->second);
                    it = from.erase(it);
                }
            };
            split(components, partComponents);
            JsonValue::Object entities = logic["entities"].asObject();
            split(entities, partLogic);
            logic["entities"] = JsonValue(std::move(entities));
            for (const char* key : { "messages", "hear", "facts" })
            {
                JsonValue::Array rest;
                for (const JsonValue& v : logic[key].asArray())
                {
                    const auto part = of.find(key[0] == 'm' ? v["to"].asString() : v[1].asString());
                    if (part == of.end()) rest.push_back(v);
                    else lists[part->second][key].push_back(v);
                }
                logic[key] = JsonValue(std::move(rest));
            }
        }
        for (usize i = 0; i < c.parts.size(); ++i)
        {
            const Collected::One& p = c.parts[i];
            JsonValue::Object state;
            if (p.here)
            {
                JsonValue::Object l;
                l["entities"] = JsonValue(std::move(partLogic[i]));
                for (auto& [key, a] : lists[i]) l[key] = JsonValue(std::move(a));
                JsonValue::Array pictures;
                for (const JsonValue& v : p.pictures) if (v.isObject()) pictures.push_back(v);
                state = closed(*p.base, JsonValue::Array(p.roots.begin(), p.roots.end()), std::move(partComponents[i]), std::move(l), std::move(pictures)).asObject();
            }
            else if (p.state) state = p.state->asObject();
            state.erase("guests");
            if (!p.guests.empty())
            {
                JsonValue::Array guests;
                for (const auto& g : p.guests) guests.push_back(*g);
                state["guests"] = JsonValue(std::move(guests));
            }
            if (p.cell) state["cell"] = JsonValue(JsonValue::Array{ JsonValue(p.x), JsonValue(p.z) });
            out[uuidText(p.key)] = JsonValue(std::move(state));
        }
        return JsonValue(std::move(out));
    }
}
