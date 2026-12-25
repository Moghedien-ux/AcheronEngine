#include <Acheron/Story/Story.h>
#include <Acheron/Anim/Face.h>
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Game/GameServices.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/Script/Expression.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::story
{
    using script::Value;
    using script::ValueKind;

    namespace
    {
        constexpr u32 kMaxSteps = 32;               // stages a quest goes through in one frame
        constexpr std::string_view kTalkScreen = "Talk", kCutScreen = "Cutscene";

        game::FactValue factOf(const Value& v)
        {
            if (v.kind() == ValueKind::Bool) return v.boolean();
            if (v.kind() == ValueKind::Number) return v.number();
            return v.isNil() ? game::FactValue(false) : game::FactValue(v.toString());
        }
        Value valueOf(const JsonValue& j)
        {
            if (j.isBool()) return j.asBool();
            if (j.isNumber()) return j.asNumber();
            return j.isString() ? Value(j.asString()) : Value{};
        }
        std::string shortNumber(f64 v) { return std::abs(v - std::round(v)) < 1e-6 ? std::format("{:.0f}", v) : std::format("{:.1f}", v); }
    }

    struct StorySystem::Cut
    {
        std::string path, name;
        CinematicSequence sequence;
        SequenceStage stage;
        EntityId asker{ ecs::kNullEntity };
        f32 time{ 0.0f }, shown{ -1.0f };           // shown: events up to here have happened; < 0: none, not even those at 0
        std::optional<std::array<f32, 7>> weather;  // as it was before
        CinematicSample sample{};
        f32 fade{ -1.0f };                          // on the screen
        i32 line{ -2 };
    };

    std::string storyPath(std::string_view name, std::string_view extension)
    {
        if (name.find('/') != std::string_view::npos || name.ends_with(extension)) return std::string(name);
        return std::format("Content/Stories/{}{}", name, extension);
    }
    bool isStoryPath(std::string_view path) noexcept { return path.ends_with(kQuestExtension) || path.ends_with(kSequenceExtension); }

    u32 scanStoryFolder(content::AssetDatabase& assets)
    {
        std::error_code ec;
        u32 count = 0;
        const std::filesystem::path root = assets.contentRoot() + "Content/Stories";
        for (auto it = std::filesystem::recursive_directory_iterator(root, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            if (!it->is_regular_file()) continue;
            const std::string disk = it->path().generic_string();
            if (!isStoryPath(disk)) continue;
            (void)assets.resolve(disk.substr(assets.contentRoot().size()), reflect::AssetKind::Script);
            ++count;
        }
        return count;
    }

    bool checkStoryFile(std::string_view path, std::string_view text, std::string& error)
    {
        if (path.ends_with(kQuestExtension)) return readQuest(text, path, error) != nullptr;
        const auto json = JsonValue::parse(std::string(text));
        if (!json) { error = json.error(); return false; }
        CinematicSequence s;
        return s.read(*json, error);
    }

    StorySystem::StorySystem() = default;
    StorySystem::~StorySystem() = default;

    // ---- the run --------------------------------------------------------------------------------------------------------
    void StorySystem::begin(entity::EntityRuntime& runtime, world::Scene& scene, content::AssetDatabase& assets, const JsonValue* saved)
    {
        end();
        m_runtime = &runtime;
        m_scene   = &scene;
        m_assets  = &assets;
        m_stats   = {};
        if (!saved) return;
        const JsonValue& talk = (*saved)["talk"];
        m_talk.speaker = talk["speaker"].asString();  // for a choice that goes on from it
        m_talk.text    = talk["text"].asString();
        if (const JsonValue& cut = (*saved)["cutscene"]; cut.isObject()) (void)openCutscene(cut["path"].asString(), ecs::kNullEntity, &cut);
    }

    void StorySystem::end()
    {
        if (m_runtime) { m_runtime->facts.erase("temp.cutscene"); m_runtime->facts.erase("temp.talking"); }
        m_runtime = nullptr;
        m_scene   = nullptr;
        m_assets  = nullptr;
        m_quests.clear();
        m_scriptsSeen   = kInvalidIndex;
        m_revision      = ~0ull;
        m_questsChanged = true;
        m_talk          = {};
        m_asked = m_goOn = m_shown = false;
        m_answer = kNoAnswerYet;
        m_cut    = nullptr;
    }

    JsonValue StorySystem::save() const
    {
        JsonValue::Object o;
        if (!m_talk.text.empty()) o["talk"] = JsonValue(JsonValue::Object{ { "speaker", m_talk.speaker }, { "text", m_talk.text } });
        if (m_cut)
        {
            JsonValue::Object c;
            c["path"] = m_cut->path;
            c["time"] = m_cut->time;
            c["shown"] = m_cut->shown;
            if (m_cut->weather) { JsonValue::Array w; for (const f32 v : *m_cut->weather) w.emplace_back(v); c["weather"] = JsonValue(std::move(w)); }
            o["cutscene"] = JsonValue(std::move(c));
        }
        return JsonValue(std::move(o));
    }

    void StorySystem::update(f32 dt)
    {
        if (!m_runtime) return;
        const auto t0 = std::chrono::steady_clock::now();
        m_stats.conditions = 0;
        updateTalk(dt);
        updateCutscene(dt);
        if (enabled) updateQuests();
        if (enabled) m_scene->registry().each<world::LookZoneComponent>([&](EntityId, world::LookZoneComponent& z) { z.holds = !z.when.empty() && isTrue(z.when); });  // T26.2
        m_stats.milliseconds = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (++m_seen <= 10) return;
        ++m_stats.frames;
        m_stats.sumMs += m_stats.milliseconds;
        m_stats.mostMs = (std::max)(m_stats.mostMs, m_stats.milliseconds);
    }

    std::string StorySystem::report() const
    {
        const StoryStats& s = m_stats;
        if (s.quests + s.lines + s.cutscenes == 0) return {};
        return std::format("Stories: {} quests ({} under way), {} lines and {} answers, {} cutscenes | CPU {:.4f} ms on average over {} frames, {:.3f} ms at most", s.quests, s.active, s.lines, s.answers, s.cutscenes, s.frames ? s.sumMs / s.frames : 0.0, s.frames, s.mostMs);
    }

    // ---- quests ---------------------------------------------------------------------------------------------------------
    void StorySystem::findQuests()
    {
        const std::vector<u64>& scripts = m_assets->scripts();
        if (scripts.size() != m_scriptsSeen)
        {
            m_scriptsSeen = scripts.size();
            std::erase_if(m_quests, [&](const QuestView& q) { return !m_assets->script(q.asset); });
            for (const u64 id : scripts)
            {
                const content::ScriptAsset* a = m_assets->script(id);
                if (!a || !a->path.ends_with(kQuestExtension) || std::any_of(m_quests.begin(), m_quests.end(), [&](const QuestView& q) { return q.asset == id; })) continue;
                QuestView& q = m_quests.emplace_back();
                q.asset = id;
                q.path  = a->path;
                q.name  = std::filesystem::path(a->path).stem().string();
                q.fact  = "quest." + q.name;
            }
            std::sort(m_quests.begin(), m_quests.end(), [](const QuestView& a, const QuestView& b) { return a.name < b.name; });
        }
        bool other = false;
        for (QuestView& q : m_quests)
        {
            const content::ScriptAsset* a = m_assets->script(q.asset);
            if (!a || (a->source.data() == q.source && a->source.size() == q.size && a->lastWrite == q.written)) continue;
            q.source  = a->source.data();
            q.size    = a->source.size();
            q.written = a->lastWrite;
            std::string error;
            if (auto read = readQuest(a->source, a->path, error)) { q.quest = std::move(read); q.error.clear(); }
            else { q.error = std::move(error); ACH_LOG_WARN("Story", "{}: {}", q.path, q.error); }
            q.tooFast = false;
            m_questsChanged = other = true;
        }
        if (!other) return;
        m_revision = ~0ull;  // look at everything again
        m_readers.clear();
        for (u32 i = 0; i < m_quests.size(); ++i)
        {
            const auto reads = [&](const std::string& fact) { std::vector<u32>& r = m_readers[fact]; if (r.empty() || r.back() != i) r.push_back(i); };
            const auto readsAll = [&](const FactExpr& e) { for (const std::string& f : e.facts) reads(f); };
            reads(m_quests[i].fact);
            if (!m_quests[i].quest) continue;
            readsAll(m_quests[i].quest->starts);
            for (const Stage& s : m_quests[i].quest->stages)
            {
                for (const Goal& g : s.goals) readsAll(g.when);
                for (const Stage::Way& w : s.ways) readsAll(w.when);
            }
        }
    }

    const StorySystem::QuestView* StorySystem::quest(std::string_view name) const noexcept
    {
        const auto it = std::find_if(m_quests.begin(), m_quests.end(), [&](const QuestView& q) { return q.name == name || q.path == name; });
        return it == m_quests.end() ? nullptr : &*it;
    }

    Value StorySystem::evaluate(const FactExpr& e)
    {
        ++m_stats.conditions;
        for (u32 i = 0; i < e.facts.size(); ++i)
        {
            const game::FactValue* f = m_runtime->facts.find(e.facts[i]);
            e.code->set(i, f ? std::visit([](const auto& v) { return Value(v); }, *f) : Value(0.0));
        }
        Value v;
        if (e.code->evaluate({ m_scene, m_assets, m_runtime, nullptr, m_runtime->time(), ecs::kNullEntity }, v)) return v;
        return {};
    }

    bool StorySystem::isTrue(const std::string& condition)
    {
        if (!m_runtime || !m_scene) return false;
        auto [it, isNew] = m_conditions.try_emplace(condition);
        FactExpr& e = it->second;
        if (isNew)
        {
            std::string inside, error;
            e.facts = script::Expression::names(condition, &inside);
            std::vector<std::string> inputs;
            for (usize i = 0; i < e.facts.size(); ++i) inputs.push_back(std::format("in{}_", i));
            if (const auto code = script::Expression::compile(inside, inputs, error)) e.code = std::make_shared<script::Expression>(code);
            else ACH_LOG_WARN("Story", "'{}' is no condition: {}", condition, error);
        }
        return e.code && evaluate(e).truthy();
    }

    void StorySystem::look(QuestView& q)
    {
        std::vector<GoalView> now;
        if (q.quest && q.stage != kInvalidIndex)
            for (const Goal& g : q.quest->stages[q.stage].goals)
            {
                const Value v = evaluate(g.when);
                GoalView& view = now.emplace_back();
                view.text     = g.text;
                view.optional = g.optional;
                view.of       = g.of;
                view.number   = g.of > 0.0 ? std::clamp(v.toNumber(), 0.0, g.of) : 0.0;
                view.reached  = g.of > 0.0 ? view.number >= g.of : v.truthy();
            }
        const bool same = std::equal(now.begin(), now.end(), q.goals.begin(), q.goals.end(), [](const GoalView& a, const GoalView& b) { return a.text == b.text && a.reached == b.reached && a.optional == b.optional && a.number == b.number && a.of == b.of; });
        if (same) return;
        q.goals = std::move(now);
        m_questsChanged = true;
    }

    bool StorySystem::enter(QuestView& q, u32 stage)
    {
        const std::shared_ptr<const Quest> keep = q.quest;
        const Stage& s = keep->stages[stage];
        const std::string before = q.stage == kInvalidIndex ? std::string() : keep->stages[q.stage].name;
        q.stage = stage;
        m_questsChanged = true;
        m_runtime->facts.set(q.fact, s.name);
        for (const Stage::Effect& e : s.sets) m_runtime->facts.set(e.fact, factOf(evaluate(e.value)));
        m_runtime->send(ecs::kNullEntity, ecs::kNullEntity, m_runtime->declareMessage("questChanged"), { q.name, s.name, before });
        if (!quiet) ACH_LOG_INFO("Story", "Quest {}: {}", q.name, s.name);
        return true;
    }

    bool StorySystem::beginQuest(std::string_view name)
    {
        if (!m_runtime || !enabled) return false;
        findQuests();
        QuestView* q = const_cast<QuestView*>(quest(name));
        if (!q || !q->quest) { ACH_LOG_WARN("Story", "There is no quest '{}'.", name); return false; }
        const game::FactValue* f = m_runtime->facts.find(q->fact);
        const std::string now = f ? game::factToString(*f) : std::string();
        if (!now.empty() && !(q->quest->repeats && (now == kDone || now == kFailed))) return false;
        q->stage = kInvalidIndex;
        return enter(*q, 0);
    }

    bool StorySystem::setQuest(std::string_view name, std::string_view stage)
    {
        if (!m_runtime || !enabled) return false;
        findQuests();
        QuestView* q = const_cast<QuestView*>(quest(name));
        const u32 at = q && q->quest ? q->quest->find(stage) : kInvalidIndex;
        if (at == kInvalidIndex)
        {
            if (q && q->quest) ACH_LOG_WARN("Story", "Quest '{}' has no stage '{}'.", name, stage);
            else ACH_LOG_WARN("Story", "There is no quest '{}'.", name);
            return false;
        }
        const game::FactValue* f = m_runtime->facts.find(q->fact);
        if (f && game::factToString(*f) == stage) return true;
        q->stage = f ? q->quest->find(game::factToString(*f)) : kInvalidIndex;
        return enter(*q, at);
    }

    // As far as it goes now.
    void StorySystem::follow(QuestView& q)
    {
        const game::Facts& facts = m_runtime->facts;
        const game::FactValue* f = facts.find(q.fact);
        const std::string* name = f ? std::get_if<std::string>(f) : nullptr;
        if (const u32 now = name ? q.quest->find(*name) : kInvalidIndex; now != q.stage) { q.stage = now; m_questsChanged = true; }
        q.live = q.stage == kInvalidIndex && !f && q.quest->starts.calls;
        if (q.stage == kInvalidIndex && !f && q.quest->starts.code && evaluate(q.quest->starts).truthy()) (void)enter(q, 0);
        for (u32 steps = 0; q.stage != kInvalidIndex && !q.tooFast;)
        {
            look(q);
            const Stage& s = q.quest->stages[q.stage];
            if (s.ends()) break;
            u32 to = kInvalidIndex;
            for (const Stage::Way& w : s.ways) if (evaluate(w.when).truthy()) { to = w.to; break; }
            if (to == kInvalidIndex && std::all_of(q.goals.begin(), q.goals.end(), [](const GoalView& g) { return g.optional || g.reached; })) to = s.next;
            if (to == kInvalidIndex || to == q.stage) break;
            if (++steps > kMaxSteps)
            {
                q.tooFast = true;  // until one of its facts changes
                if (!quiet) ACH_LOG_WARN("Story", "{}: goes round and round between its stages (now '{}')", q.path, s.name);
                break;
            }
            (void)enter(q, to);
        }
        if (q.stage == kInvalidIndex)
        {
            if (!q.goals.empty()) { q.goals.clear(); m_questsChanged = true; }
            return;
        }
        const Stage& s = q.quest->stages[q.stage];
        q.live = !s.ends() && (std::any_of(s.goals.begin(), s.goals.end(), [](const Goal& g) { return g.when.calls; }) || std::any_of(s.ways.begin(), s.ways.end(), [](const Stage::Way& w) { return w.when.calls; }));
    }

    void StorySystem::updateQuests()
    {
        findQuests();
        game::Facts& facts = m_runtime->facts;
        // What one quest sets, another may wait for.
        for (u32 round = 0; round < 8; ++round)
        {
            const u64 now = facts.revision();
            if (!facts.changedSince(m_revision, [&](const std::string& name) { if (const auto it = m_readers.find(name); it != m_readers.end()) for (const u32 i : it->second) m_quests[i].dirty = true; }))
                for (QuestView& q : m_quests) q.dirty = true;
            m_revision = now;
            bool any = false;
            for (QuestView& q : m_quests)
            {
                if (!q.dirty && !(round == 0 && q.live)) continue;
                any = true;
                if (q.dirty && round == 0) q.tooFast = false;
                q.dirty = false;
                if (q.quest) follow(q);
            }
            if (!any) break;
        }
        m_stats.active = 0;
        for (const QuestView& q : m_quests) m_stats.active += q.quest && q.stage != kInvalidIndex && !q.quest->stages[q.stage].ends();
        m_stats.quests = static_cast<u32>(m_quests.size());
        if (m_questsChanged) showQuests();
    }

    void StorySystem::showQuests()
    {
        m_questsChanged = false;
        if (!m_runtime->game) return;
        std::vector<game::GameServices::ScreenRow> quests, goals;
        for (const QuestView& q : m_quests)
        {
            if (!q.quest || q.stage == kInvalidIndex) continue;
            const Stage& s = q.quest->stages[q.stage];
            quests.push_back({ { "name", q.name }, { "title", q.quest->title }, { "about", q.quest->about }, { "text", s.text }, { "stage", s.name },
                               { "active", !s.ends() }, { "done", s.name == kDone }, { "failed", s.name == kFailed } });
            if (s.ends()) continue;
            for (const GoalView& g : q.goals)
                goals.push_back({ { "quest", q.name }, { "title", q.quest->title }, { "reached", g.reached }, { "optional", g.optional },
                                  { "text", g.of > 0.0 ? std::format("{}  {}/{}", g.text, shortNumber(g.number), shortNumber(g.of)) : g.text } });
        }
        m_runtime->facts.set("temp.goals", static_cast<f64>(goals.size()));
        m_runtime->game->setScreenList("quests", std::move(quests));
        m_runtime->game->setScreenList("goals", std::move(goals));
    }

    // ---- conversations --------------------------------------------------------------------------------------------------
    std::string StorySystem::nameOf(EntityId asker, const Value& speaker) const
    {
        if (speaker.isString()) return speaker.string();
        const EntityId e = speaker.isNil() ? asker : speaker.toEntity();
        if (!m_scene || !m_scene->isValid(e)) return {};
        if (auto* i = m_scene->registry().tryGet<entity::ClassInstanceComponent>(e))
            if (const std::string* n = i->values.find<std::string>("speakerName"); n && !n->empty()) return *n;
        return m_scene->name(e);
    }

    bool StorySystem::lineOver(EntityId asker, const Value& speaker, const std::string& text, u64 voice, f32 seconds)
    {
        if (!m_runtime || !enabled || text.empty()) return true;
        if (speaker.kind() == ValueKind::Entity && !m_scene->isValid(speaker.toEntity())) return true;  // whoever said it is gone
        if (m_talk.active)
        {
            if (m_talk.choosing || m_talk.asker != asker || m_talk.text != text) return false;  // one after the other
            m_asked = true;
            if (!m_goOn) return false;
            m_talk.active = m_goOn = false;
            if (m_voice && m_runtime->audio) m_runtime->audio->stop(m_voice, 0.06f);
            if (m_scene->isValid(m_speaker)) anim::silence(*m_scene, m_speaker);
            m_voice = 0;
            ++m_stats.lines;
            return true;
        }
        m_talk = { true, false, asker, nameOf(asker, speaker), text, {} };
        m_asked   = true;
        m_goOn    = m_shown = false;
        m_time    = 0.0f;
        m_seconds = seconds;
        // T26.7: it comes from the one who speaks, and moves its face; a voice that is only a name has none.
        const EntityId from = speaker.kind() == ValueKind::Entity ? speaker.toEntity() : asker;
        const bool embodied = m_scene->isValid(from) && (speaker.isNil() || speaker.kind() == ValueKind::Entity);
        m_speaker = embodied ? from : ecs::kNullEntity;
        m_voice   = 0;
        const EntityId to = from == asker ? ecs::kNullEntity : asker;
        if (voice && m_runtime->audio)
        {
            audio::SoundCall c;
            c.sound = voice; c.voice = embodied; c.entity = m_speaker; c.to = to;
            c.at = m_scene->isValid(from) ? m_scene->transform(from).worldPosition.toFloat() : Vec3{};
            m_voice = m_runtime->audio->play(*m_assets, c);
        }
        if (embodied && !m_voice)  // nobody recorded it, or nothing can be heard here
        {
            if (m_assets->audioClip(voice)) (void)anim::speak(*m_scene, from, audio::spoken(*m_assets, voice), 0, 0.0f, 1.0f, to);
            else (void)anim::speakText(*m_scene, from, text, to);
        }
        return false;
    }

    i32 StorySystem::answerOf(EntityId asker, const Value& speaker, const std::string& question, std::span<const std::string> answers, std::span<const bool> open)
    {
        std::vector<std::pair<i32, std::string>> now;
        for (usize i = 0; i < answers.size(); ++i) if (i >= open.size() || open[i]) now.emplace_back(static_cast<i32>(i), answers[i]);
        if (!m_runtime || now.empty())
        {
            if (m_talk.active && m_talk.choosing && m_talk.asker == asker) m_talk.active = false;
            return kNoAnswers;
        }
        if (!enabled) return now[0].first;
        if (m_talk.active)
        {
            if (!m_talk.choosing || m_talk.asker != asker) return kNoAnswerYet;
            m_asked = true;
            if (now != m_talk.answers) { m_talk.answers = std::move(now); m_shown = false; m_answer = kNoAnswerYet; }
            if (m_answer == kNoAnswerYet) return kNoAnswerYet;
            const i32 given = std::exchange(m_answer, kNoAnswerYet);
            m_talk.active = m_talk.choosing = false;
            ++m_stats.answers;
            return given;
        }
        if (!question.empty()) { m_talk.speaker = nameOf(asker, speaker); m_talk.text = question; }
        m_talk.active   = m_talk.choosing = true;
        m_talk.asker    = asker;
        m_talk.answers  = std::move(now);
        m_asked  = true;
        m_goOn   = m_shown = false;
        m_answer = kNoAnswerYet;
        m_time   = 0.0f;
        return kNoAnswerYet;
    }

    void StorySystem::next() { if (m_talk.active && !m_talk.choosing && m_shown) m_goOn = true; }
    void StorySystem::choose(i32 answer)
    {
        if (m_talk.active && m_talk.choosing && m_shown && std::any_of(m_talk.answers.begin(), m_talk.answers.end(), [&](const auto& a) { return a.first == answer; })) m_answer = answer;
    }

    void StorySystem::showTalk()
    {
        m_shown = true;
        m_runtime->facts.set("temp.talking", true);  // the interface can hide what is in the way
        game::GameServices* g = m_runtime->game;
        if (!g) return;
        std::vector<game::GameServices::ScreenRow> rows;
        if (m_talk.choosing)
            for (const auto& [index, text] : m_talk.answers) rows.push_back({ { "text", text }, { "number", static_cast<f64>(rows.size() + 1) }, { "action", std::format("answer:{}", index) } });
        g->setScreenList("answers", std::move(rows));
        (void)g->showScreen(std::string(kTalkScreen));
        (void)g->setScreenValue(std::string(kTalkScreen), "speaker", m_talk.speaker);
        (void)g->setScreenValue(std::string(kTalkScreen), "text", m_talk.text);
        (void)g->setScreenValue(std::string(kTalkScreen), "choosing", m_talk.choosing);
    }

    void StorySystem::hideTalk()
    {
        m_talk  = {};
        m_shown = m_goOn = false;
        m_runtime->facts.erase("temp.talking");
        if (m_runtime->game) m_runtime->game->hideScreen(std::string(kTalkScreen));
    }

    void StorySystem::updateTalk(f32 dt)
    {
        // Nobody asks any more: its script has ended, or was stopped, or its entity is gone.
        if (!m_asked) { if (m_shown || m_talk.active) hideTalk(); return; }
        if (!m_talk.active) { hideTalk(); m_asked = false; return; }  // the last line is over
        if (!m_shown) showTalk();
        else if (!m_talk.choosing && m_seconds > 0.0f && (m_time += dt) >= m_seconds) m_goOn = true;
        // Entities are asked for their waits once a frame; without time nobody is.
        if (dt > 0.0f) m_asked = false;
    }

    // ---- cutscenes ------------------------------------------------------------------------------------------------------
    bool StorySystem::playCutscene(std::string_view name, EntityId asker)
    {
        if (!m_runtime) return false;
        if (m_cut) closeCutscene(true);
        if (!openCutscene(storyPath(name, kSequenceExtension), asker, nullptr)) return false;
        if (!enabled) closeCutscene(true);
        return true;
    }

    bool StorySystem::openCutscene(const std::string& path, EntityId asker, const JsonValue* saved)
    {
        const u64 id = m_assets->resolve(path, reflect::AssetKind::Script);
        const content::ScriptAsset* a = m_assets->script(id);
        if (!a) { ACH_LOG_WARN("Story", "There is no cutscene '{}'.", path); return false; }
        auto cut = std::make_unique<Cut>();
        std::string error;
        if (const auto json = JsonValue::parse(a->source); !json) error = json.error();
        else (void)cut->sequence.read(*json, error);
        if (!error.empty()) { ACH_LOG_WARN("Story", "{}: {}", path, error); return false; }
        cut->path  = path;
        cut->name  = std::filesystem::path(path).stem().string();
        cut->asker = asker;
        m_cut = std::move(cut);
        std::vector<std::string> problems;
        m_cut->stage.bind(m_cut->sequence, *m_scene, &problems);
        for (const std::string& p : problems) ACH_LOG_WARN("Story", "{}: {}", path, p);
        if (m_cut->sequence.hasWeather)
            m_scene->registry().each<world::EnvironmentComponent>([&](EntityId, world::EnvironmentComponent& e) {
                if (!m_cut->weather) m_cut->weather = { e.cloudCoverage, e.cloudDensity, e.cloudType, e.heightFogDensity, e.fogNoise, e.cirrusCoverage, e.exposureEV }; });
        if (saved)
        {
            m_cut->time  = std::clamp((*saved)["time"].asFloat(), 0.0f, m_cut->sequence.duration);
            m_cut->shown = (*saved)["shown"].asFloat(m_cut->time);
            if (const JsonValue& w = (*saved)["weather"]; m_cut->weather && w.size() == 7) for (usize i = 0; i < 7; ++i) (*m_cut->weather)[i] = w[i].asFloat();
        }
        m_runtime->facts.set("temp.cutscene", true);
        ++m_stats.cutscenes;
        if (m_runtime->game)
        {
            (void)m_runtime->game->showScreen(std::string(kCutScreen));
            (void)m_runtime->game->setScreenValue(std::string(kCutScreen), "canSkip", m_cut->sequence.skippable);
        }
        return true;
    }

    void StorySystem::fire(f32 from, f32 to, bool skipped)
    {
        const std::unique_ptr<Cut>& cut = m_cut;
        const auto now = [&](f32 t) { return t > from && t <= to; };
        for (const SequenceTrack& t : cut->sequence.tracks)
            for (const SequenceTrack::Clip& c : t.clips)
            {
                if (!now(c.time) || (skipped && !c.stays)) continue;
                const EntityId e = m_scene->findByName(t.entity);
                if (!m_scene->isValid(e)) continue;
                world::PlayOptions o;
                o.bone   = c.bone;
                o.rate   = c.rate;
                o.fadeIn = skipped ? 0.0f : c.fade;
                o.stays  = c.stays;
                if (!world::playLayer(*m_scene, *m_assets, world::characterOf(*m_scene, e), m_assets->resolve(c.clip, reflect::AssetKind::AnimClip), o))
                    ACH_LOG_WARN("Story", "{}: {} cannot play '{}'", cut->path, t.entity, c.clip);
            }
        if (m_runtime->audio && !skipped)
            for (const CinematicSequence::Sound& s : cut->sequence.sounds)
            {
                if (!now(s.time)) continue;
                const EntityId e = s.at.empty() ? ecs::kNullEntity : m_scene->findByName(s.at);
                const Vec3 at = m_scene->isValid(e) ? m_scene->transform(e).worldPosition.toFloat() : cut->sample.position;
                audio::SoundCall call;
                call.sound = m_assets->resolve(s.sound, reflect::AssetKind::Audio); call.at = at; call.volume = s.volume;
                if (m_scene->isValid(e)) call.entity = e;  // T26.7: it goes with this one, and one with a face speaks it if it is a voice
                (void)m_runtime->audio->play(*m_assets, call);
            }
        for (const CinematicSequence::Message& m : cut->sequence.messages)
        {
            if (!now(m.time)) continue;
            const EntityId e = m.to.empty() ? ecs::kNullEntity : m_scene->findByName(m.to);
            if (!m.to.empty() && !m_scene->isValid(e)) { ACH_LOG_WARN("Story", "{}: there is no entity '{}' for the message '{}'", cut->path, m.to, m.name); continue; }
            const entity::MessageType type = m_runtime->declareMessage(m.name);
            const Value v = valueOf(m.value);
            if (v.isNil()) m_runtime->send(ecs::kNullEntity, e, type);
            else if (v.kind() == ValueKind::Bool) m_runtime->send(ecs::kNullEntity, e, type, { v.boolean() });
            else if (v.isNumber()) m_runtime->send(ecs::kNullEntity, e, type, { static_cast<f32>(v.number()) });
            else m_runtime->send(ecs::kNullEntity, e, type, { v.string() });
        }
    }

    void StorySystem::updateCutscene(f32 dt)
    {
        if (!m_cut) return;
        Cut& c = *m_cut;
        if (c.shown >= 0.0f) c.time += dt;  // its first picture is the one at 0, however long the frame was
        if (c.time > c.sequence.duration || (c.time >= c.sequence.duration && c.shown >= c.sequence.duration)) { closeCutscene(false); return; }
        if (!c.sequence.keys.empty()) c.sample = c.sequence.sample(c.time);
        fire(c.shown, c.time, false);
        c.shown = c.time;
        c.stage.pose(*m_scene, c.time);
        if (c.sequence.hasWeather) m_scene->registry().each<world::EnvironmentComponent>([&](EntityId, world::EnvironmentComponent& e) { applyWeather(c.sample, e); });
        if (!c.sequence.keys.empty())
        {
            m_shot.view   = { DVec3(c.sample.position), c.sample.yaw, c.sample.pitch, c.sample.fovDegrees };
            m_shot.blend  = c.sequence.blendIn;
            m_shot.back   = c.sequence.blendOut;
            m_shot.number = c.sample.shot;
        }
        if (game::GameServices* g = m_runtime->game)
        {
            const std::string screen(kCutScreen);
            f32 fade[4]{};
            c.sequence.fade.sample(c.time, fade, 1);
            if (fade[0] != c.fade) { c.fade = fade[0]; (void)g->setScreenValue(screen, "fade", static_cast<f64>(c.fade)); }
            i32 line = -1;
            for (usize i = 0; i < c.sequence.lines.size(); ++i) if (const auto& l = c.sequence.lines[i]; c.time >= l.time && c.time < l.time + l.seconds) line = static_cast<i32>(i);
            if (line != c.line)
            {
                c.line = line;
                std::string who, text;
                if (line >= 0)
                {
                    const auto& l = c.sequence.lines[static_cast<usize>(line)];
                    text = l.text;
                    const EntityId e = l.who.empty() ? ecs::kNullEntity : m_scene->findByName(l.who);
                    who = m_scene->isValid(e) ? nameOf(e, {}) : l.who;
                }
                (void)g->setScreenValue(screen, "speaker", who);
                (void)g->setScreenValue(screen, "text", text);
            }
        }
    }

    void StorySystem::closeCutscene(bool skipped)
    {
        Cut& c = *m_cut;
        // What it leaves behind is the same, watched or not.
        fire(c.shown, c.sequence.duration, skipped);
        c.stage.pose(*m_scene, c.sequence.duration);
        if (c.weather)
            m_scene->registry().each<world::EnvironmentComponent>([&](EntityId, world::EnvironmentComponent& e) {
                const auto& w = *c.weather;
                e.cloudCoverage = w[0]; e.cloudDensity = w[1]; e.cloudType = w[2]; e.heightFogDensity = w[3]; e.fogNoise = w[4]; e.cirrusCoverage = w[5]; e.exposureEV = w[6]; });
        const std::unique_ptr<Cut> over = std::move(m_cut);
        m_runtime->facts.erase("temp.cutscene");
        if (m_runtime->game) m_runtime->game->hideScreen(std::string(kCutScreen));
        const entity::MessageType type = m_runtime->declareMessage("cutsceneOver");
        m_runtime->send(ecs::kNullEntity, m_scene->isValid(over->asker) ? over->asker : ecs::kNullEntity, type, { over->name, skipped });
    }

    void StorySystem::stopCutscene() { if (m_cut) closeCutscene(true); }
    bool StorySystem::canSkip() const noexcept { return m_cut && m_cut->sequence.skippable; }
    std::string StorySystem::cutscene() const { return m_cut ? m_cut->path : std::string(); }
    f64 StorySystem::cutsceneTime() const noexcept { return m_cut ? m_cut->time : 0.0; }
    const world::CameraShot* StorySystem::shot() const noexcept { return m_cut && m_cut->shown >= 0.0f && !m_cut->sequence.keys.empty() ? &m_shot : nullptr; }

    bool StorySystem::depthOfField(render::DepthOfFieldParams& out) const
    {
        if (!shot() || !m_cut->sample.hasDof) return false;
        out = {};
        out.enabled       = true;
        out.focusDistance = m_cut->sample.focusDistance;
        out.fStop         = m_cut->sample.fStop;
        out.focalLengthMm = m_cut->sample.focalLengthMm;
        out.cinematic     = true;
        return true;
    }

    void StorySystem::applyTime(render::RenderSettings& settings)
    {
        const f32 hours = shot() ? m_cut->sample.timeOfDay : -1.0f;
        if (hours >= 0.0f)
        {
            if (!m_clock) m_clock = Clock{ settings.daySpeed, settings.timeOverride };
            settings.daySpeed     = 0.0f;
            settings.timeOverride = hours;
        }
        else if (m_clock)
        {
            settings.daySpeed     = m_clock->speed;
            settings.timeOverride = m_clock->over;
            m_clock.reset();
        }
    }
}
