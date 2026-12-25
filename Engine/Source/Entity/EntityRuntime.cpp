#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/World/Breaking.h>
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/World/Levels.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/Story/Story.h>
#include <Acheron/Anim/Ragdoll.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/World/Combat.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_set>

namespace acheron::entity
{
    using reflect::uuidOf;
    using reflect::uuidText;
    static const JsonValue kNothing;
    static LogicRegistry* s_hostLogic = nullptr;

    LogicRegistry& LogicRegistry::instance()
    {
        static LogicRegistry s;
        return s_hostLogic ? *s_hostLogic : s;
    }

    void LogicRegistry::share(LogicRegistry* host) { s_hostLogic = host; }
    void LogicRegistry::remove(std::string_view name) { std::erase_if(m_logic, [&](const auto& l) { return l->name == name; }); }

    void LogicRegistry::add(std::string name, Factory factory)
    {
        auto info  = std::make_shared<LogicInfo>();
        info->name = std::move(name);
        info->make = std::move(factory);
        add(std::move(info));
    }

    void LogicRegistry::add(std::shared_ptr<const LogicInfo> info)
    {
        for (auto& l : m_logic) if (l->name == info->name) { l = std::move(info); return; }
        m_logic.push_back(std::move(info));
    }

    std::shared_ptr<const LogicInfo> LogicRegistry::find(std::string_view name) const
    {
        for (const auto& l : m_logic) if (l->name == name) return l;
        return nullptr;
    }

    std::unique_ptr<EntityLogic> LogicRegistry::make(std::string_view name) const
    {
        const std::shared_ptr<const LogicInfo> info = find(name);
        std::unique_ptr<EntityLogic> logic = info ? info->make() : nullptr;
        if (logic) logic->info = info;
        return logic;
    }

    std::vector<std::string> LogicRegistry::names() const
    {
        std::vector<std::string> out;
        for (const auto& l : m_logic) out.push_back(l->name);
        return out;
    }

    // ---- life -------------------------------------------------------------------------------------------------------
    void EntityRuntime::begin(world::Scene& scene, content::AssetDatabase& assets, const JsonValue* saved)
    {
        reset();
        m_scene  = &scene;
        m_assets = &assets;
        if (minds) minds->reset();
        if (saved && saved->isObject())
        {
            m_saved.push_back(std::make_shared<const JsonValue>(*saved));
            m_time  = (*saved)["time"].asNumber();
        }
        facts.changed = [this](const std::string& name, const game::FactValue& value) {
            if (m_factWatchers.empty()) return;
            const MessageType type = declareMessage("factChanged");
            const MessageValue v = std::visit([](const auto& x) -> MessageValue {
                if constexpr (std::is_same_v<std::decay_t<decltype(x)>, f64>) return x == std::floor(x) && std::abs(x) < 2147483647.0 ? MessageValue(static_cast<i32>(x)) : MessageValue(static_cast<f32>(x));
                else return x;
            }, value);
            for (const auto& [pattern, who] : m_factWatchers) if (game::factMatches(pattern, name) && m_scene && m_scene->isValid(who)) send(who, who, type, { name, v });
        };
    }


    void EntityRuntime::end()
    {
        if (m_scene)
        {
            for (u32 i = 0; i < m_slots.size(); ++i)
            {
                if (!m_slots[i].logic || !m_slots[i].started || !m_scene->isValid(m_slots[i].entity)) continue;
                EntityContext ctx = contextOf(m_slots[i].entity);
                m_slots[i].logic->dispatchStop(ctx);
            }
        }
        reset();
    }

    void EntityRuntime::reset()
    {
        m_scene  = nullptr;
        m_assets = nullptr;
        m_input  = nullptr;
        m_time   = 0.0;
        m_frame  = m_nextPhase = m_asleep = 0;
        m_sceneRevision = 0;
        m_slots.clear();
        m_freeSlots.clear();
        m_starting.clear();
        m_due.clear();
        m_slotOf.clear();
        for (auto& l : m_lists) l.clear();
        m_queue.clear();
        m_round.clear();
        m_later.clear();
        m_doomed.clear();
        m_wakes.clear();
        m_nextWake = 0;
        m_stats = {};
        m_saved.clear();
        m_factWatchers.clear();
        for (MessageInfo& t : m_types) t.hearers.clear();
        facts.changed = nullptr;
    }

    void EntityRuntime::findNew()
    {
        if (m_scene->revision() == m_sceneRevision) return;
        m_sceneRevision = m_scene->revision();
        for (u32 i = 0; i < m_slots.size(); ++i)
        {
            if (m_slots[i].logic && !m_scene->isValid(m_slots[i].entity)) removeSlot(i);
        }
        m_stats.instances = 0;
        m_slotOf.resize((std::max)(m_slotOf.size(), m_scene->registry().indexCapacity()), kInvalidIndex);
        std::vector<std::pair<u32, std::shared_ptr<const EntityClass>>> changed;
        bool streams = false;  // T25.4: pieces that are not complete
        m_scene->registry().each<world::StreamedComponent>([&](EntityId, const world::StreamedComponent& s) { streams |= s.arriving; });
        m_scene->registry().each<ClassInstanceComponent>([&](EntityId e, const ClassInstanceComponent& i) {
            if (!i.resolved) return;
            ++m_stats.instances;
            if (streams) { EntityId top = e; for (EntityId p = m_scene->parentOf(top); m_scene->isValid(p); p = m_scene->parentOf(p)) top = p; if (const auto* s = m_scene->registry().tryGet<world::StreamedComponent>(top); s && s->arriving) return; }
            if (const u32 slot = m_slotOf[e.index]; slot != kInvalidIndex)
            {
                if (m_slots[slot].cls != i.resolved) changed.emplace_back(slot, i.resolved);
                return;
            }
            if (i.resolved->logic.empty()) return;
            if (net && !net->runsHere(e)) return;  // T25.8
            std::unique_ptr<EntityLogic> logic = makeLogic(i.resolved);
            if (!logic) return;
            u32 slot;
            if (m_freeSlots.empty()) { slot = static_cast<u32>(m_slots.size()); m_slots.emplace_back(); }
            else { slot = m_freeSlots.back(); m_freeSlots.pop_back(); }
            Slot& s = m_slots[slot];
            s = Slot{};
            s.entity         = e;
            s.logic          = std::move(logic);
            s.cls            = i.resolved;
            s.lastUpdate     = m_time;
            useSettings(s);
            m_slotOf[e.index] = slot;
            m_starting.push_back(slot);
        });
        for (const auto& [slot, cls] : changed) exchange(slot, cls);
    }

    void EntityRuntime::useSettings(Slot& s)
    {
        s.updateNear     = s.cls->settings.updateNear;
        s.updateSleep    = s.cls->settings.updateSleep;
        s.updateInterval = s.cls->settings.updateInterval;
    }

    std::unique_ptr<EntityLogic> EntityRuntime::makeLogic(const std::shared_ptr<const EntityClass>& cls) const
    {
        std::unique_ptr<EntityLogic> top;
        u32 layer = 0;
        for (const std::string& name : cls->logic)
        {
            const bool isScript = script::isScriptPath(name);
            std::unique_ptr<EntityLogic> logic = isScript ? script::makeScriptLogic(*m_assets, cls, layer++, top.get()) : LogicRegistry::instance().make(name);
            if (!logic)
            {
                static std::vector<std::string> told;
                if (!isScript && std::find(told.begin(), told.end(), name) == told.end())
                {
                    told.push_back(name);
                    ACH_LOG_WARN("Entities", "'{}' uses the unknown logic '{}'.", cls->path, name);
                }
                return nullptr;
            }
            logic->name  = name;
            logic->below = std::move(top);
            top = std::move(logic);
        }
        return top;
    }

    // The parent's logic first: its messages and starting values are there when the next one needs them.
    void EntityRuntime::prepare(EntityLogic& logic, EntityContext& ctx, EntityLogic* before)
    {
        if (logic.below) prepare(*logic.below, ctx, before);
        if (const LogicInfo* info = logic.info.get(); info && info->object)
        {
            const EntityLogic* old = before;
            while (old && (old->name != logic.name || !old->info || !old->info->object)) old = old->below.get();
            void* object = info->object(logic);
            const auto* instance = m_scene->registry().tryGet<ClassInstanceComponent>(ctx.self);
            for (const reflect::FieldInfo& f : info->type.fields)
            {
                const reflect::TypeInfo* from = f.hidden ? (old ? &old->info->type : nullptr) : (instance ? instance->values.type() : nullptr);
                const reflect::FieldInfo* s = from ? from->field(f.name) : nullptr;
                if (!s || s->type != f.type || s->isArray != f.isArray) continue;
                const void* source = f.hidden ? old->info->object(const_cast<EntityLogic&>(*old)) : instance->values.data();
                reflect::copyValue(f, static_cast<u8*>(object) + f.offset, static_cast<const u8*>(source) + s->offset);
            }
        }
        logic.prepare(ctx);
        if (before) logic.adopt(ctx, *before);
    }

    // The class of a running entity changed: new logic, old state.
    void EntityRuntime::exchange(u32 slot, const std::shared_ptr<const EntityClass>& cls)
    {
        if (cls->logic.empty()) { removeSlot(slot); return; }
        m_slots[slot].cls = cls;
        useSettings(m_slots[slot]);
        std::unique_ptr<EntityLogic> logic = makeLogic(cls);
        if (!logic) return;  // broken for now: goes on with the last one that worked
        std::unique_ptr<EntityLogic> before = std::move(m_slots[slot].logic);
        m_slots[slot].logic = std::move(logic);
        if (!m_slots[slot].started) return;
        EntityContext ctx = contextOf(m_slots[slot].entity);
        prepare(*m_slots[slot].logic, ctx, before.get());
        interrupt(*m_slots[slot].logic, ctx);
        bool wantsUpdate = false;
        for (const EntityLogic* l = m_slots[slot].logic.get(); l; l = l->below.get()) wantsUpdate |= l->wantsUpdate();
        m_slots[slot].wantsUpdate = wantsUpdate;
        if (wantsUpdate) { if (m_slots[slot].rate == kInvalidIndex) place(slot, 0); }
        else unplace(slot);
        ++m_stats.reloaded;
    }

    void EntityRuntime::startNew()
    {
        for (u32 guard = 0; guard < 16; ++guard)
        {
            findNew();
            if (m_starting.empty()) return;
            // By uuid: the same scene starts in the same order however its entities lie in memory.
            std::vector<u32> starting;
            starting.swap(m_starting);
            std::sort(starting.begin(), starting.end(), [&](u32 a, u32 b) { return m_scene->uuid(m_slots[a].entity) < m_scene->uuid(m_slots[b].entity); });
            for (const u32 slot : starting)
            {
                EntityLogic* logic = m_slots[slot].logic.get();
                if (!logic || !m_scene->isValid(m_slots[slot].entity)) continue;
                EntityContext ctx = contextOf(m_slots[slot].entity);
                m_slots[slot].started = true;
                prepare(*logic, ctx, nullptr);
                const JsonValue* saved = &kNothing;
                if (!m_saved.empty())
                {
                    const std::string id = uuidText(m_scene->uuid(ctx.self));
                    for (const auto& s : m_saved) if ((*s)["entities"].contains(id)) saved = &(*s)["entities"][id];
                }
                if (saved->isObject()) restore(slot, *saved);
                else logic->dispatchStart(ctx);
                bool wantsUpdate = false;
                for (const EntityLogic* l = logic; l; l = l->below.get()) wantsUpdate |= l->wantsUpdate();
                m_slots[slot].wantsUpdate = wantsUpdate;
                if (wantsUpdate) place(slot, 0);
            }
        }
        ACH_LOG_WARN("Entities", "Entities keep making new entities when they start; the rest starts in the next frame.");
    }

    void EntityRuntime::removeSlot(u32 slot)
    {
        unplace(slot);
        if (m_slots[slot].entity.index < m_slotOf.size() && m_slotOf[m_slots[slot].entity.index] == slot) m_slotOf[m_slots[slot].entity.index] = kInvalidIndex;
        std::erase(m_starting, slot);
        m_slots[slot] = Slot{};
        m_freeSlots.push_back(slot);
    }

    EntityId EntityRuntime::spawn(u64 classId, const DVec3& position, const Quat& rotation, EntityId parent)
    {
        if (!m_scene) return ecs::kNullEntity;
        if (net && !net->maySpawn(classId)) return ecs::kNullEntity;  // T25.8
        const EntityId e = m_assets->classLibrary().spawn(*m_scene, classId, position, rotation, parent);
        if (m_scene->isValid(e)) m_scene->updateTree(e);
        if (net && m_scene->isValid(e)) net->spawned(e, classId);  // T25.8
        return e;
    }

    void EntityRuntime::destroy(EntityId e)
    {
        if (!m_scene || !m_scene->isValid(e) || std::find(m_doomed.begin(), m_doomed.end(), e) != m_doomed.end()) return;
        if (net) net->destroyed(e);  // T25.8
        m_doomed.push_back(e);
    }

    EntityLogic* EntityRuntime::logicOf(EntityId e) const
    {
        const u32 slot = e.index < m_slotOf.size() ? m_slotOf[e.index] : kInvalidIndex;
        return slot != kInvalidIndex && m_slots[slot].entity == e ? m_slots[slot].logic.get() : nullptr;
    }

    void EntityRuntime::wake(EntityId e, f64 time)
    {
        const u32 slot = e.index < m_slotOf.size() ? m_slotOf[e.index] : kInvalidIndex;
        if (slot == kInvalidIndex || m_slots[slot].entity != e || time >= m_slots[slot].wakeAt) return;
        m_slots[slot].wakeAt = time;
        m_wakes.push_back({ time, m_nextWake++, e });
        std::push_heap(m_wakes.begin(), m_wakes.end(), [](const Wake& a, const Wake& b) { return a.time != b.time ? a.time > b.time : a.order > b.order; });
    }

    void EntityRuntime::runTimers()
    {
        const u64 end = m_nextWake;  // what is asked for meanwhile is for the next frame
        while (!m_wakes.empty() && m_wakes.front().time <= m_time && m_wakes.front().order < end)
        {
            const Wake w = m_wakes.front();
            std::pop_heap(m_wakes.begin(), m_wakes.end(), [](const Wake& a, const Wake& b) { return a.time != b.time ? a.time > b.time : a.order > b.order; });
            m_wakes.pop_back();
            const u32 slot = w.entity.index < m_slotOf.size() ? m_slotOf[w.entity.index] : kInvalidIndex;
            if (slot == kInvalidIndex || m_slots[slot].entity != w.entity || m_slots[slot].wakeAt != w.time || !m_scene->isValid(w.entity)) continue;
            m_slots[slot].wakeAt = std::numeric_limits<f64>::infinity();
            EntityContext ctx = contextOf(w.entity);
            for (EntityLogic* l = m_slots[slot].logic.get(); l; l = l->below.get()) l->timer(ctx);
            ++m_stats.timers;
        }
    }

    void EntityRuntime::collided(EntityId a, EntityId b, f32 speed)
    {
        if (!m_scene) return;
        const MessageType type = declareMessage("collision");
        const auto tell = [&](EntityId e, EntityId other) {
            while (m_scene->isValid(e) && !logicOf(e)) e = m_scene->parentOf(e);
            if (m_scene->isValid(e)) send(other, e, type, { reflect::EntityRef{ m_scene->isValid(other) ? m_scene->uuid(other) : 0 }, speed });
        };
        tell(a, b);
        tell(b, a);
    }

    void EntityRuntime::jointBroke(EntityId e)
    {
        if (!m_scene || !m_scene->isValid(e)) return;
        const EntityId joint = e;
        while (m_scene->isValid(e) && !logicOf(e)) e = m_scene->parentOf(e);
        if (m_scene->isValid(e)) send(joint, e, declareMessage("jointBroken"), { reflect::EntityRef{ m_scene->uuid(joint) } });
    }

    void EntityRuntime::broke(std::span<const world::BreakEvent> events)
    {
        if (!m_scene) return;
        for (const world::BreakEvent& b : events)
        {
            if (!m_scene->isValid(b.thing)) continue;
            if (b.whole) { destroy(b.thing); continue; }
            if (b.effect) (void)spawn(b.effect, b.at);
            if (b.sound && audio) { audio::SoundCall s; s.sound = b.sound; s.at = b.at.toFloat(); (void)audio->play(*m_assets, s); }
            if (m_scene->localPlayer() > 0) continue;
            EntityId e = b.thing;
            while (m_scene->isValid(e) && !logicOf(e)) e = m_scene->parentOf(e);
            if (m_scene->isValid(e)) send(b.thing, e, declareMessage("broken"), { static_cast<i32>(b.pieces), b.at });
        }
    }

    void EntityRuntime::afterAnimation()
    {
        if (!m_scene) return;
        // The parts of a character play the same clip: the first one speaks for all.
        static thread_local std::vector<EntityId> told;
        told.clear();
        static thread_local std::vector<EntityId> toldStates;
        toldStates.clear();
        m_scene->registry().each<world::SkinnedMeshComponent>([&](EntityId e, const world::SkinnedMeshComponent& s) {
            if (!s.firedEvents.empty())
            {
                const EntityId who = world::characterOf(*m_scene, e);
                if (std::find(told.begin(), told.end(), who) == told.end())
                {
                    told.push_back(who);
                    for (const auto& [name, value] : s.firedEvents) send(e, e, declareMessage("animEvent"), { name, value });
                }
            }
            if (!s.stateEvents.empty())
            {
                const EntityId who = world::characterOf(*m_scene, e);
                if (std::find(toldStates.begin(), toldStates.end(), who) == toldStates.end())
                {
                    toldStates.push_back(who);
                    for (const auto& ev : s.stateEvents)
                        send(e, e, declareMessage(ev.entered ? "animStateEnter" : "animStateExit"), { ev.state, ev.layer });
                }
            }
        });
        for (const anim::RagdollEvent& e : anim::ragdollEvents()) send(e.character, e.character, declareMessage(e.stands ? "stoodUp" : "cameToRest"));  // T23.4
        static thread_local std::vector<world::HitEvent> hits;
        hits.clear();
        world::updateHits(*m_scene, *m_assets, hits);
        for (const world::HitEvent& h : hits)
            send(h.volume, h.volume, declareMessage("hit"), { reflect::EntityRef{ m_scene->isValid(h.target) ? m_scene->uuid(h.target) : 0 }, h.point.toFloat(), h.bone, h.direction });
    }

    void EntityRuntime::overlapped(EntityId trigger, EntityId other, bool entered)
    {
        if (!m_scene) return;
        while (m_scene->isValid(trigger) && !logicOf(trigger)) trigger = m_scene->parentOf(trigger);
        if (!m_scene->isValid(trigger)) return;
        // Of an instance, tell the instance, not the part that touched.
        if (const EntityId whole = m_scene->isValid(other) ? ClassLibrary::instanceRoot(*m_scene, other) : ecs::kNullEntity; m_scene->isValid(whole)) other = whole;
        send(other, trigger, declareMessage(entered ? "enter" : "leave"), { reflect::EntityRef{ m_scene->isValid(other) ? m_scene->uuid(other) : 0 } });
    }

    // ---- update rates -----------------------------------------------------------------------------------------------
    void EntityRuntime::place(u32 slot, u32 rate)
    {
        Slot& s = m_slots[slot];
        if (s.rate == rate) return;
        unplace(slot);
        const u32 period = rate == kRates ? kSleepCheck : 1u << rate;
        s.rate  = rate;
        s.phase = m_nextPhase++ % period;  // one after the other: the lists stay equally long
        auto& l = list(rate, s.phase);
        s.place = static_cast<u32>(l.size());
        l.push_back(slot);
        if (rate == kRates) ++m_asleep;
    }

    void EntityRuntime::unplace(u32 slot)
    {
        Slot& s = m_slots[slot];
        if (s.rate == kInvalidIndex) return;
        auto& l = list(s.rate, s.phase);
        l[s.place] = l.back();
        m_slots[l[s.place]].place = s.place;
        l.pop_back();
        if (s.rate == kRates) --m_asleep;
        s.rate = kInvalidIndex;
    }

    u32 EntityRuntime::wantedRate(const Slot& s, std::span<const Viewer> viewers) const
    {
        if (!useRates || s.updateSleep <= 0.0f || viewers.empty()) return 0;
        const DVec3 p = m_scene->transform(s.entity).worldPosition;
        u32 best = kRates;
        for (const Viewer& v : viewers)
        {
            const Vec3 to   = (p - v.position).toFloat();
            const f32 dist2 = to.lengthSq();
            u32 rate = 0;
            if (dist2 >= s.updateSleep * s.updateSleep) rate = kRates;
            else if (dist2 > s.updateNear * s.updateNear)
            {
                const f32 dist = std::sqrt(dist2);
                const f32 far01 = (dist - s.updateNear) / (std::max)(s.updateSleep - s.updateNear, 1e-3f);
                rate = 1u + static_cast<u32>(far01 * static_cast<f32>(kRates - 2));
                if (Vec3::dot(to, v.forward) < v.cosHalfAngle * dist) ++rate;  // not in the picture
                rate = (std::min)(rate, kRates - 1);
            }
            best = (std::min)(best, rate);
        }
        return m_time < s.awakeUntil ? (std::min)(best, 2u) : best;
    }

    void EntityRuntime::tick(f32 dt, std::span<const Viewer> viewers, const platform::InputState* input)
    {
        if (!m_scene) return;
        const auto begin = std::chrono::steady_clock::now();
        m_input = input;
        m_time += dt;
        m_stats.updated = m_stats.messages = m_stats.timers = 0;
        startNew();
        if (!m_saved.empty())
        {
            const std::vector<std::shared_ptr<const JsonValue>> all = std::move(m_saved);
            m_saved.clear();
            for (const auto& s : all) restoreMessages(*s);
        }
        {
            static thread_local std::vector<world::AttributeEvent> events;  // T21.6
            events.clear();
            world::updateAttributes(*m_scene, dt, events);
            for (const world::AttributeEvent& e : events) send(e.entity, e.entity, declareMessage(e.effectEnded ? "effectEnded" : "attributeEmpty"), { e.name });
        }
        if (minds) minds->update(*this, *m_scene, *m_assets, dt, viewers);  // T24.2
        deliver();
        runTimers();

        // Entities may start, change their rate or go away meanwhile, so the lists are gathered first.
        m_due.clear();
        for (u32 r = 0; r <= kRates; ++r)
        {
            const u32 period = r == kRates ? kSleepCheck : 1u << r;
            const auto& l = list(r, m_frame % period);
            m_due.insert(m_due.end(), l.begin(), l.end());
        }
        for (usize i = 0; i < m_due.size(); ++i)
        {
            const u32 slot = m_due[i];
            if (!m_slots[slot].logic || !m_scene->isValid(m_slots[slot].entity)) continue;
            const u32 rate = wantedRate(m_slots[slot], viewers);
            if (rate != m_slots[slot].rate) place(slot, rate);
            if (rate == kRates) { m_slots[slot].lastUpdate = m_time; continue; }
            const f32 since = static_cast<f32>(m_time - m_slots[slot].lastUpdate);
            if (since <= 0.0f || since + 1e-5f < m_slots[slot].updateInterval) continue;
            m_slots[slot].lastUpdate = m_time;
            EntityContext ctx = contextOf(m_slots[slot].entity);
            m_slots[slot].logic->dispatchUpdate(ctx, since);
            ++m_stats.updated;
        }
        startNew();
        deliver();
        if (story) story->update(dt);  // T24.3: after everybody has asked for their lines and changed the facts
        for (usize i = 0; i < m_doomed.size(); ++i)
        {
            const EntityId e = m_doomed[i];
            if (!m_scene->isValid(e)) continue;
            const auto stop = [&](auto&& self, EntityId x) -> void {
                const std::vector<EntityId> children = m_scene->childrenOf(x);
                for (const EntityId c : children) self(self, c);
                if (EntityLogic* logic = logicOf(x))
                {
                    const u32 slot = m_slotOf[x.index];
                    EntityContext ctx = contextOf(x);
                    if (m_slots[slot].started) logic->dispatchStop(ctx);
                    removeSlot(slot);
                }
            };
            stop(stop, e);
            m_scene->destroyEntity(e);
        }
        m_doomed.clear();
        ++m_frame;
        m_stats.withLogic    = static_cast<u32>(m_slots.size() - m_freeSlots.size());
        m_stats.asleep       = m_asleep;
        m_stats.messagesLeft = static_cast<u32>(m_queue.size());
        m_stats.milliseconds = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }

    bool EntityRuntime::asleep(EntityId e) const noexcept
    {
        if (e.index >= m_slotOf.size()) return false;
        const u32 slot = m_slotOf[e.index];
        return slot < m_slots.size() && m_slots[slot].entity == e && m_slots[slot].rate == kRates;
    }

    // ---- messages ---------------------------------------------------------------------------------------------------
    MessageType EntityRuntime::declareMessage(std::string_view name, i32 order)
    {
        for (u32 i = 0; i < m_types.size(); ++i)
        {
            if (m_types[i].name != name) continue;
            if (order != 0) m_types[i].order = order;
            return i;
        }
        m_types.push_back({ std::string(name), order, {} });
        return static_cast<MessageType>(m_types.size() - 1);
    }

    void EntityRuntime::listen(MessageType type, i32 order, std::function<void(const Message&)> fn)
    {
        auto& l = m_types[type].listeners;
        const auto at = std::upper_bound(l.begin(), l.end(), order, [](i32 o, const auto& x) { return o < x.first; });
        l.emplace(at, order, std::move(fn));
    }

    void EntityRuntime::send(Message message, f32 delaySeconds)
    {
        if (!m_scene || message.type >= m_types.size()) return;
        if (net && net->passOn(message)) return;  // T25.8
        if (delaySeconds > 0.0f) m_later.push_back({ std::move(message), m_time + delaySeconds });
        else m_queue.push_back(std::move(message));
    }

    void EntityRuntime::send(EntityId from, EntityId to, MessageType type, std::initializer_list<MessageValue> values, f32 delaySeconds)
    {
        Message m;
        m.type = type;
        m.from = from;
        m.to   = to;
        usize i = 0;
        for (const MessageValue& v : values) if (i < m.values.size()) m.values[i++] = v;
        send(std::move(m), delaySeconds);
    }

    void EntityRuntime::tell(EntityId to, const Message& m)
    {
        if (!m_scene->isValid(to)) return;
        EntityLogic* logic = logicOf(to);
        if (!logic) return;
        const u32 slot = m_slotOf[to.index];
        if (!m_slots[slot].started) return;
        m_slots[slot].awakeUntil = m_time + 1.0;
        if (m_slots[slot].rate == kRates) { m_slots[slot].lastUpdate = m_time; place(slot, 0); }
        EntityContext ctx = contextOf(to);
        logic->dispatchMessage(ctx, m);
    }

    void EntityRuntime::hear(MessageType type, EntityId listener)
    {
        if (!m_scene || type >= m_types.size() || !m_scene->isValid(listener)) return;
        auto& h = m_types[type].hearers;
        std::erase_if(h, [&](EntityId e) { return !m_scene->isValid(e) || e == listener; });
        h.push_back(listener);
    }

    void EntityRuntime::watchFacts(std::string pattern, EntityId listener)
    {
        if (!m_scene || !m_scene->isValid(listener) || pattern.empty()) return;
        std::erase_if(m_factWatchers, [&](const auto& w) { return !m_scene->isValid(w.second) || (w.second == listener && w.first == pattern); });
        m_factWatchers.emplace_back(std::move(pattern), listener);
    }

    // ---- saved games (T21.7) ------------------------------------------------------------------------------------------
    namespace
    {
        JsonValue valueToJson(const content::AssetDatabase& assets, const MessageValue& v)
        {
            return std::visit([&](const auto& x) -> JsonValue {
                using T = std::decay_t<decltype(x)>;
                JsonValue::Object o;
                if constexpr (std::is_same_v<T, std::monostate>) return JsonValue();
                else if constexpr (std::is_same_v<T, Vec3> || std::is_same_v<T, DVec3>)
                    o[std::is_same_v<T, Vec3> ? "vec" : "dvec"] = JsonValue(JsonValue::Array{ JsonValue(x.x), JsonValue(x.y), JsonValue(x.z) });
                else if constexpr (std::is_same_v<T, reflect::EntityRef>) o["entity"] = uuidText(x.uuid);
                else if constexpr (std::is_same_v<T, reflect::AssetRef>) o["asset"] = assets.pathOf(x.id);
                else if constexpr (std::is_same_v<T, i32>) o["int"] = x;
                else return JsonValue(x);
                return JsonValue(std::move(o));
            }, v);
        }

        MessageValue valueFromJson(const JsonValue& j)
        {
            if (j.isBool()) return j.asBool();
            if (j.isNumber()) return j.asFloat();
            if (j.isString()) return j.asString();
            if (const JsonValue& v = j["vec"]; v.isArray()) return Vec3{ v[0].asFloat(), v[1].asFloat(), v[2].asFloat() };
            if (const JsonValue& v = j["dvec"]; v.isArray()) return DVec3{ v[0].asNumber(), v[1].asNumber(), v[2].asNumber() };
            if (j.contains("entity")) return reflect::EntityRef{ uuidOf(j["entity"].asString()) };
            if (j.contains("asset")) return reflect::AssetRef{ content::AssetDatabase::idFromPath(j["asset"].asString()) };
            if (j.contains("int")) return j["int"].asInt();
            return std::monostate{};
        }
    }

    JsonValue EntityRuntime::messageToJson(const Message& m, f64 due) const
    {
        const auto name = [&](EntityId e) { return m_scene->isValid(e) ? uuidText(m_scene->uuid(e)) : std::string(); };
        JsonValue::Object o;
        o["name"] = m_types[m.type].name;
        o["from"] = name(m.from);
        o["to"]   = name(m.to);
        o["due"]  = due;
        JsonValue::Array values;
        for (const MessageValue& v : m.values) values.push_back(valueToJson(*m_assets, v));
        o["values"] = JsonValue(std::move(values));
        return JsonValue(std::move(o));
    }

    JsonValue EntityRuntime::stateOf(const Slot& s) const
    {
        const EntityContext ctx = contextOf(s.entity);
        JsonValue::Object one, logics;
        for (const EntityLogic* l = s.logic.get(); l; l = l->below.get())
        {
            JsonValue::Object own;
            if (l->info && l->info->object)
            {
                JsonValue::Object fields;
                const void* object = l->info->object(const_cast<EntityLogic&>(*l));
                for (const reflect::FieldInfo& f : l->info->type.fields)
                    if (f.hidden) fields[f.name] = reflect::valueToJson(f, static_cast<const u8*>(object) + f.offset, &m_assets->resolver());
                if (!fields.empty()) own["fields"] = JsonValue(std::move(fields));
            }
            l->save(ctx, own);
            if (!own.empty()) logics[l->name] = JsonValue(std::move(own));
        }
        if (!logics.empty()) one["logic"] = JsonValue(std::move(logics));
        if (std::isfinite(s.wakeAt)) one["wakeAt"] = s.wakeAt;
        return JsonValue(std::move(one));
    }

    JsonValue EntityRuntime::leave(const std::vector<EntityId>& trees)
    {
        JsonValue::Object out, entities;
        if (!m_scene) return JsonValue(std::move(out));
        std::vector<EntityId> all;
        const auto gather = [&](auto&& self, EntityId e) -> void { all.push_back(e); for (const EntityId c : m_scene->childrenOf(e)) if (m_scene->isValid(c)) self(self, c); };
        for (const EntityId e : trees) gather(gather, e);
        const std::unordered_set<u64> mine = [&] { std::unordered_set<u64> s; for (const EntityId e : all) s.insert((static_cast<u64>(e.generation) << 32) | e.index); return s; }();
        const auto isMine = [&](EntityId e) { return e && mine.contains((static_cast<u64>(e.generation) << 32) | e.index); };

        JsonValue::Array messages, hearers, watchers;
        std::erase_if(m_queue, [&](const Message& m) { if (!isMine(m.to)) return false; messages.push_back(messageToJson(m, 0.0)); return true; });
        std::erase_if(m_later, [&](const Queued& q) { if (!isMine(q.message.to)) return false; messages.push_back(messageToJson(q.message, q.due)); return true; });
        const auto pair = [&](JsonValue::Array& to, const std::string& what, EntityId who) { to.emplace_back(JsonValue::Array{ JsonValue(what), JsonValue(uuidText(m_scene->uuid(who))) }); };
        for (MessageInfo& t : m_types) std::erase_if(t.hearers, [&](EntityId e) { if (!isMine(e)) return false; pair(hearers, t.name, e); return true; });
        std::erase_if(m_factWatchers, [&](const auto& w) { if (!isMine(w.second)) return false; pair(watchers, w.first, w.second); return true; });
        // All states first: stop() of one may change another.
        for (const EntityId e : all)
            if (const u32 slot = e.index < m_slotOf.size() ? m_slotOf[e.index] : kInvalidIndex; slot != kInvalidIndex && m_slots[slot].entity == e && m_slots[slot].started)
                entities[uuidText(m_scene->uuid(e))] = stateOf(m_slots[slot]);
        for (const EntityId e : all)
        {
            const u32 slot = e.index < m_slotOf.size() ? m_slotOf[e.index] : kInvalidIndex;
            if (slot == kInvalidIndex || !(m_slots[slot].entity == e)) continue;
            EntityContext ctx = contextOf(e);
            if (m_slots[slot].started) m_slots[slot].logic->dispatchStop(ctx);
            removeSlot(slot);
        }
        out["entities"] = JsonValue(std::move(entities));
        if (!messages.empty()) out["messages"] = JsonValue(std::move(messages));
        if (!hearers.empty()) out["hear"] = JsonValue(std::move(hearers));
        if (!watchers.empty()) out["facts"] = JsonValue(std::move(watchers));
        return JsonValue(std::move(out));
    }

    void EntityRuntime::arrive(std::shared_ptr<const JsonValue> saved)
    {
        if (m_scene && saved && saved->isObject()) m_saved.push_back(std::move(saved));
    }

    JsonValue EntityRuntime::saveState(JobSystem* jobs) const
    {
        JsonValue::Object out;
        if (!m_scene) return JsonValue(std::move(out));
        const auto name = [&](EntityId e) { return m_scene->isValid(e) ? uuidText(m_scene->uuid(e)) : std::string(); };
        out["time"] = m_time;
        JsonValue::Object entities;
        std::vector<const Slot*> all;
        for (const Slot& s : m_slots) if (s.logic && s.started && m_scene->isValid(s.entity)) all.push_back(&s);
        std::vector<JsonValue> states(all.size());
        const auto some = [&](usize begin, usize end) { for (usize i = begin; i < end; ++i) states[i] = stateOf(*all[i]); };
        if (jobs) jobs->parallelFor(all.size(), 32, some);
        else some(0, all.size());
        for (usize i = 0; i < all.size(); ++i) entities[name(all[i]->entity)] = std::move(states[i]);
        out["entities"] = JsonValue(std::move(entities));

        JsonValue::Array messages;
        for (const Message& m : m_queue) messages.push_back(messageToJson(m, 0.0));
        for (const Queued& q : m_later) messages.push_back(messageToJson(q.message, q.due));
        out["messages"] = JsonValue(std::move(messages));

        JsonValue::Array hearers, watchers;
        const auto pair = [&](JsonValue::Array& to, const std::string& what, EntityId who) { if (m_scene->isValid(who)) to.emplace_back(JsonValue::Array{ JsonValue(what), JsonValue(name(who)) }); };
        for (const MessageInfo& t : m_types) for (const EntityId e : t.hearers) pair(hearers, t.name, e);
        for (const auto& [pattern, who] : m_factWatchers) pair(watchers, pattern, who);
        out["hear"]  = JsonValue(std::move(hearers));
        out["facts"] = JsonValue(std::move(watchers));
        return JsonValue(std::move(out));
    }

    void EntityRuntime::restore(u32 slot, const JsonValue& saved)
    {
        EntityContext ctx = contextOf(m_slots[slot].entity);
        std::vector<EntityLogic*> chain;  // the parent's logic first
        for (EntityLogic* l = m_slots[slot].logic.get(); l; l = l->below.get()) chain.insert(chain.begin(), l);
        for (EntityLogic* l : chain)
        {
            const JsonValue& own = saved["logic"][l->name];
            if (!own.isObject()) continue;
            if (l->info && l->info->object)
                for (const reflect::FieldInfo& f : l->info->type.fields)
                    if (f.hidden && own["fields"].contains(f.name)) reflect::valueFromJson(f, static_cast<u8*>(l->info->object(*l)) + f.offset, own["fields"][f.name], &m_assets->resolver());
            l->load(ctx, own);
        }
        if (saved.contains("wakeAt")) wake(ctx.self, saved["wakeAt"].asNumber());
        interrupt(*m_slots[slot].logic, ctx);
    }

    void EntityRuntime::interrupt(EntityLogic& logic, EntityContext& ctx)
    {
        bool lost = false;
        for (EntityLogic* l = &logic; l; l = l->below.get()) lost |= l->interrupted();
        if (!lost) return;
        Message m;
        m.type = declareMessage("interrupted");
        m.from = m.to = ctx.self;
        // Each script of the chain for itself, the parent's first.
        const auto resume = [&](auto& again, EntityLogic& l) -> void {
            if (l.below && !l.replaces(ctx, Event::Start, 0)) again(again, *l.below);
            if (l.handles(ctx, m.type)) l.message(ctx, m);
            else l.start(ctx);
        };
        resume(resume, logic);
    }

    void EntityRuntime::restoreMessages(const JsonValue& saved)
    {
        const auto who = [&](const JsonValue& j) { return m_scene->findByUuid(uuidOf(j.asString())); };
        for (const JsonValue& j : saved["messages"].asArray())
        {
            Queued q;
            q.message.type = declareMessage(j["name"].asString());
            q.message.from = who(j["from"]);
            q.message.to   = who(j["to"]);
            for (usize i = 0; i < q.message.values.size(); ++i) q.message.values[i] = valueFromJson(j["values"][i]);
            q.due = j["due"].asNumber();
            m_later.push_back(std::move(q));
        }
        for (const JsonValue& j : saved["hear"].asArray()) hear(declareMessage(j[0].asString()), who(j[1]));
        for (const JsonValue& j : saved["facts"].asArray()) watchFacts(j[0].asString(), who(j[1]));
    }

    void EntityRuntime::deliver()
    {
        if (!m_later.empty())
        {
            std::stable_sort(m_later.begin(), m_later.end(), [](const Queued& a, const Queued& b) { return a.due < b.due; });
            usize n = 0;
            for (; n < m_later.size() && m_later[n].due <= m_time; ++n) m_queue.push_back(std::move(m_later[n].message));
            m_later.erase(m_later.begin(), m_later.begin() + static_cast<std::ptrdiff_t>(n));
        }
        for (u32 round = 0; round < kMaxRounds && !m_queue.empty(); ++round)
        {
            m_round.clear();
            m_round.swap(m_queue);
            std::stable_sort(m_round.begin(), m_round.end(), [&](const Message& a, const Message& b) { return m_types[a.type].order < m_types[b.type].order; });
            for (Message& m : m_round)
            {
                ++m_stats.messages;
                for (usize i = 0; i < m_types[m.type].listeners.size(); ++i) m_types[m.type].listeners[i].second(m);
                if (m_types[m.type].name == "damage")  // T25.9: damage(amount, from, point) also breaks what can break
                    if (const EntityId thing = world::breakableOf(*m_scene, m.to); m_scene->isValid(thing))
                    {
                        const auto* f = std::get_if<f32>(&m.values[0]);
                        const auto* n = std::get_if<i32>(&m.values[0]);
                        const auto* p = std::get_if<Vec3>(&m.values[2]);
                        const auto* d = std::get_if<DVec3>(&m.values[2]);
                        const f32 amount = f ? *f : n ? static_cast<f32>(*n) : 0.0f;
                        const DVec3 at = p ? DVec3(*p) : d ? *d : m_scene->transform(m.to).worldPosition;
                        Vec3 way = m_scene->isValid(m.from) ? (at - m_scene->transform(m.from).worldPosition).toFloat() : Vec3{};
                        way.y *= 0.3f;
                        (void)world::breakAt(*m_scene, { at, amount, 0.0f, way.lengthSq() > 1e-4f ? way.normalized() * (std::min)(1.5f + amount * 0.08f, 8.0f) : Vec3{}, 0.0f }, m.to);
                        if (m_scene->registry().has<world::PieceComponent>(m.to)) m.to = thing;
                    }
                while (m_scene->isValid(m.to) && !logicOf(m.to)) m.to = m_scene->parentOf(m.to);  // a part passes it on to its instance
                tell(m.to, m);
                for (usize i = 0; i < m_types[m.type].hearers.size(); ++i) if (const EntityId h = m_types[m.type].hearers[i]; h != m.to) tell(h, m);
            }
            startNew();
        }
    }
}
