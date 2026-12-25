#include <Acheron/Net/NetGame.h>
#include "NetState.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/Script/ScriptLogic.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace acheron::net
{
    using namespace world;
    using ecs::EntityId;
    using entity::ClassInstanceComponent;
    using entity::ClassNode;
    using entity::EntityClass;
    using entity::NetworkMode;
    using platform::InputState;
    using reflect::FieldInfo;
    using reflect::TypeInfo;
    using script::NetKind;
    using script::Value;
    using script::ValueKind;

    namespace
    {
        constexpr u32 kMagic = 0x38484341u;  // changes with what the packets say
        constexpr f64 kSilence = 12.0, kSilenceLoading = 60.0;  // seconds until somebody counts as gone
        constexpr u32 kPacketsPerRound = 6;
        constexpr f64 kLongestFrame = 0.1;

        enum class Kind : u8 { Search = 1, Here, Hello, Cookie, Join, Welcome, No, Data, Bye };
        enum class Say : u8 { Level = 1, Census, Facts, Item, Away, Event, Players, Ready, Got, Want, Tell };
        enum class EventKind : u8 { Native, Spawn, Message };

        u64 mix(u64 h, u64 v) { h = (h ^ v) * 0xBF58476D1CE4E5B9ull; return h ^ (h >> 29); }
        u64 hashOf(std::string_view s) { u64 h = 14695981039346656037ull; for (const char c : s) h = (h ^ static_cast<u8>(c)) * 1099511628211ull; return h; }

        BitWriter head(Kind k) { BitWriter w; w.bits(kMagic, 32); w.bits(static_cast<u8>(k), 8); return w; }
        BitWriter message(Say s) { BitWriter w; w.bits(static_cast<u8>(s), 8); return w; }
        void evenOut(BitWriter& w) { w.bits(0, static_cast<u32>((8 - w.bitCount() % 8) % 8)); }

        // "buy, vote" has "vote"
        bool listed(std::string_view list, std::string_view name)
        {
            for (usize at = 0; at < list.size();)
            {
                const usize from = list.find_first_not_of(" ,;", at);
                if (from == std::string_view::npos) return false;
                at = (std::min)(list.find_first_of(" ,;", from), list.size());
                if (list.substr(from, at - from) == name) return true;
            }
            return false;
        }

        // ---- values of scripts and messages: entities go by their uuid ----
        void writeScript(BitWriter& w, const Scene& scene, const Value& v, u32 depth = 0)
        {
            const ValueKind kind = v.kind() == ValueKind::List && depth > 3 ? ValueKind::Nil : v.kind();
            w.bits(static_cast<u32>(kind), 3);
            switch (kind)
            {
            case ValueKind::Bool:   w.flag(v.boolean()); break;
            case ValueKind::Number: { const f64 n = v.number(); const bool half = static_cast<f64>(static_cast<f32>(n)) == n; w.flag(half); if (half) w.real(static_cast<f32>(n)); else w.real64(n); break; }
            case ValueKind::Vec3:   w.vec(v.vec3()); break;
            case ValueKind::Entity: w.bits(scene.isValid(v.toEntity()) ? scene.uuid(v.toEntity()) : 0, 64); break;
            case ValueKind::Asset:  w.bits(v.assetId(), 64); break;
            case ValueKind::String: w.text(v.string()); break;
            case ValueKind::List:   w.number(v.items().size()); for (const Value& x : v.items()) writeScript(w, scene, x, depth + 1); break;
            default: break;
            }
        }
        Value readScript(BitReader& r, const Scene& scene, u32 depth = 0)
        {
            switch (static_cast<ValueKind>(r.bits(3)))
            {
            case ValueKind::Bool:   return Value(r.flag());
            case ValueKind::Number: return r.flag() ? Value(r.real()) : Value(r.real64());
            case ValueKind::Vec3:   return Value(r.vec());
            case ValueKind::Entity: return Value(scene.findByUuid(r.bits(64)));
            case ValueKind::Asset:  return Value::asset(r.bits(64));
            case ValueKind::String: return Value(r.text());
            case ValueKind::List:
            {
                const u64 n = r.number();
                if (depth > 4 || n > r.left()) { r.fail(); return {}; }
                std::vector<Value> items;
                for (u64 i = 0; i < n && r.ok(); ++i) items.push_back(readScript(r, scene, depth + 1));
                return Value::list(std::move(items));
            }
            default: return {};
            }
        }

        void writeMessage(BitWriter& w, const entity::MessageValue& v)
        {
            w.bits(v.index(), 4);
            std::visit([&](const auto& x) {
                using T = std::decay_t<decltype(x)>;
                if constexpr (std::is_same_v<T, bool>) w.flag(x);
                else if constexpr (std::is_same_v<T, i32>) w.whole(x);
                else if constexpr (std::is_same_v<T, f32>) w.real(x);
                else if constexpr (std::is_same_v<T, Vec3>) w.vec(x);
                else if constexpr (std::is_same_v<T, DVec3>) { w.real64(x.x); w.real64(x.y); w.real64(x.z); }
                else if constexpr (std::is_same_v<T, std::string>) w.text(x);
                else if constexpr (std::is_same_v<T, reflect::EntityRef>) w.bits(x.uuid, 64);
                else if constexpr (std::is_same_v<T, reflect::AssetRef>) w.bits(x.id, 64);
            }, v);
        }
        template <usize I = 0>
        entity::MessageValue readMessage(BitReader& r, usize index)
        {
            if constexpr (I < std::variant_size_v<entity::MessageValue>)
            {
                if (index != I) return readMessage<I + 1>(r, index);
                using T = std::variant_alternative_t<I, entity::MessageValue>;
                if constexpr (std::is_same_v<T, bool>) return r.flag();
                else if constexpr (std::is_same_v<T, i32>) return static_cast<i32>(r.whole());
                else if constexpr (std::is_same_v<T, f32>) return r.real();
                else if constexpr (std::is_same_v<T, Vec3>) return r.vec();
                else if constexpr (std::is_same_v<T, DVec3>) { DVec3 v; v.x = r.real64(); v.y = r.real64(); v.z = r.real64(); return v; }
                else if constexpr (std::is_same_v<T, std::string>) return r.text(4096);
                else if constexpr (std::is_same_v<T, reflect::EntityRef>) return reflect::EntityRef{ r.bits(64) };
                else if constexpr (std::is_same_v<T, reflect::AssetRef>) return reflect::AssetRef{ r.bits(64) };
                else return T{};
            }
            else { r.fail(); return {}; }
        }

        void writeFact(BitWriter& w, const game::FactValue& v)
        {
            w.bits(v.index(), 2);
            if (const auto* b = std::get_if<bool>(&v)) w.flag(*b);
            else if (const auto* n = std::get_if<f64>(&v)) w.real64(*n);
            else w.text(std::get<std::string>(v));
        }
        game::FactValue readFact(BitReader& r)
        {
            const u64 i = r.bits(2);
            if (i == 0) return r.flag();
            if (i == 1) return r.real64();
            if (i == 2) return r.text();
            r.fail();
            return false;
        }

        // ---- one frame of a player ----
        struct Command
        {
            u32 number{ 0 };
            f32 dt{ 0.0f }, yaw{ 0.0f }, pitch{ 0.0f };
            std::vector<u8> held, pressed;
            std::vector<Vec2> way;
            [[nodiscard]] Vec3 forward() const { return { std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw) }; }
        };
        void writeCommand(BitWriter& w, const platform::InputMap& map, const Command& c, const Command* before)
        {
            w.bits(static_cast<u32>(std::lround(std::clamp(static_cast<f64>(c.dt) / kLongestFrame, 0.0, 1.0) * 65535.0)), 16);
            const bool looksSame = before && before->yaw == c.yaw && before->pitch == c.pitch;
            w.flag(looksSame);
            if (!looksSame) { w.part(std::remainder(c.yaw, kTwoPi), kPi, 16); w.part(c.pitch, kPi * 0.5f, 15); }
            const auto sameWay = [&] { for (usize i = 0; i < c.way.size(); ++i) if (c.way[i].x != before->way[i].x || c.way[i].y != before->way[i].y) return false; return true; };
            const bool same = before && before->held == c.held && before->pressed == c.pressed && before->way.size() == c.way.size() && sameWay();
            w.flag(same);
            if (same) return;
            for (usize i = 0; i < map.actions().size(); ++i)
            {
                w.flag(i < c.held.size() && c.held[i]);
                w.flag(i < c.pressed.size() && c.pressed[i]);
                if (!map.actions()[i].stick) continue;
                const Vec2 v = i < c.way.size() ? c.way[i] : Vec2{};
                const bool any = v.x != 0.0f || v.y != 0.0f;
                w.flag(any);
                if (any) { w.part(v.x, 1.0f, 9); w.part(v.y, 1.0f, 9); }
            }
        }
        Command readCommand(BitReader& r, const platform::InputMap& map, const Command* before)
        {
            Command c;
            c.dt = static_cast<f32>(static_cast<f64>(r.bits(16)) / 65535.0 * kLongestFrame);
            if (r.flag()) { if (before) { c.yaw = before->yaw; c.pitch = before->pitch; } }
            else { c.yaw = r.part(kPi, 16); c.pitch = r.part(kPi * 0.5f, 15); }
            const usize n = map.actions().size();
            if (r.flag()) { if (before) { c.held = before->held; c.pressed = before->pressed; c.way = before->way; } }
            else
            {
                c.held.resize(n); c.pressed.resize(n); c.way.resize(n);
                for (usize i = 0; i < n; ++i)
                {
                    c.held[i] = r.flag(); c.pressed[i] = r.flag();
                    if (map.actions()[i].stick && r.flag()) { c.way[i].x = r.part(1.0f, 9); c.way[i].y = r.part(1.0f, 9); }
                }
            }
            c.held.resize(n); c.pressed.resize(n); c.way.resize(n);
            return c;
        }

        // A camera that the body follows turns the body, too (see Players::begin).
        void turnBody(Scene& scene, EntityId e, f32 yaw)
        {
            const auto* rig = scene.registry().tryGet<CameraRigComponent>(e);
            if (!rig || (!rig->bodyFollows && rig->kind != CameraRigKind::FirstPerson)) return;
            auto& cc = scene.registry().get<CharacterControllerComponent>(e);
            cc.facing  = true;
            cc.faceYaw = yaw;
            if (cc.turnSpeedDegrees <= 0.0f && !cc.seated && !cc.rooted && cc.down <= 0.0f) scene.transform(e).rotation = Quat::fromAxisAngle({ 0, 1, 0 }, yaw);
        }

        // ---- the parts of an entity: the same list on every computer ----
        struct PartOf { u64 uuid; const ClassNode* node; };
        void partsOfClass(const ClassNode& node, u64 uuid, std::vector<PartOf>& out)
        {
            out.push_back({ uuid, &node });
            for (const ClassNode& c : node.children) partsOfClass(c, entity::nodeUuid(uuid, c.id), out);
        }
        const TypeInfo* valuesTypeOf(const ClassNode* node) { return node ? node->values.type() : nullptr; }

        // The component number 0 are the properties of its class.
        const TypeInfo* typeAt(usize i, const TypeInfo* values) { return i == 0 ? values : i <= sharedTypes().size() ? sharedTypes()[i - 1] : nullptr; }
        void* objectAt(Scene& scene, EntityId e, usize i)
        {
            if (i > 0) return sharedTypes()[i - 1]->get(scene.registry(), e);
            auto* inst = scene.registry().tryGet<ClassInstanceComponent>(e);
            return inst && inst->values.type() ? inst->values.data() : nullptr;
        }

        const EntityClass* classOf(const Scene& scene, EntityId e)
        {
            const auto* i = scene.isValid(e) ? scene.registry().tryGet<ClassInstanceComponent>(e) : nullptr;
            return i && i->cls.isValid() ? i->resolved.get() : nullptr;
        }
        // The nearest one above it, itself included.
        const EntityClass* classAbove(const Scene& scene, EntityId e)
        {
            for (; scene.isValid(e); e = scene.parentOf(e)) if (const EntityClass* c = classOf(scene, e)) return c;
            return nullptr;
        }
        i32 playerAbove(const Scene& scene, EntityId e)
        {
            for (; scene.isValid(e); e = scene.parentOf(e)) if (const auto* cc = scene.registry().tryGet<CharacterControllerComponent>(e)) return cc->enablePlayerInput ? cc->player : -1;
            return -1;
        }
    }

    // =====================================================================================
    // The server
    // =====================================================================================
    struct NetGame::Server
    {
        // ---- what it knows of each shared entity ----
        struct Component { u32 index{ 0 }; bool there{ false }; u32 tick{ 0 }; std::shared_ptr<void> copy; reflect::DynamicObject values; std::vector<u32> ticks; u32 newest{ 0 }; [[nodiscard]] void* object() { return index ? copy.get() : values.data(); } };
        struct Part
        {
            EntityId e{};
            u64 uuid{ 0 };
            const TypeInfo* valuesType{ nullptr };
            Pose pose;
            Vec3 scale{ 1, 1, 1 };
            u64 parent{ 0 };
            bool gone{ false }, moves{ false }, hangs{ false };  // hangs: on a bone, its place follows
            u32 poseTick{ 0 }, slowTick{ 0 }, newest{ 0 };
            std::vector<Component> components;
            std::array<std::vector<u8>, kExtras> extra;
            std::array<u32, kExtras> extraTick{};
        };
        struct Item
        {
            u32 id{ 0 };
            u64 uuid{ 0 }, cls{ 0 };
            std::shared_ptr<const EntityClass> keep;  // the nodes the parts were taken from
            std::vector<Part> parts;
            usize ofClass{ 0 };  // so many parts follow from the class, the others are named
            bool streamed{ false }, destroyed{ false }, force{ true };
            f32 range{ 150.0f };
            u32 every{ 1 }, newest{ 1 };
            DVec3 at{};
        };
        struct Known { u32 sent{ 0 }; bool has{ false }, wait{ false }; u32 last{ 0 }; };
        struct Event { std::vector<u8> bytes; f64 until{ 0.0 }; };
        struct Sent { std::vector<std::pair<u32, u32>> items; std::vector<Event> events; };
        struct Peer
        {
            Address address;
            u32 token{ 0 };
            u64 salt{ 0 };
            Link link;
            i32 number{ 0 };
            std::string name;
            bool ready{ false };
            std::unordered_map<u32, Known> known;
            std::unordered_map<u32, Sent> sent;
            std::vector<Event> events;
            u64 facts{ 0 };
            bool allFacts{ true };
            // its character
            EntityId character{};
            bool made{ false };  // for it, and it goes with it
            std::deque<Command> commands;
            u32 queued{ 0 }, done{ 0 };
            f64 credit{ 0.0 }, idle{ 0.0 };
            platform::GivenActions actions;
            InputState input;
            Vec3 forward{ 0, 0, 1 };
        };

        u64 secret{ 0 };
        std::vector<std::unique_ptr<Peer>> peers;
        std::unordered_map<u32, Item> items;
        std::unordered_map<u64, u32> itemOf;   // of every part, by EntityId::pack
        std::vector<EntityId> touched;         // plain ones that a script has changed
        u64 revision{ 0 };
        u32 nextItem{ 1 }, tick{ 1 };
        u8 epoch{ 0 };
        f64 nextRound{ 0.0 }, started{ 0.0 }, playersTold{ 0.0 };
        bool pristine{ false };                // the level is as it was made: only what changes from now on has to be said
        platform::GivenActions everybody;

        // ---- entities ----
        void addItem(NetGame& g, EntityId e, bool withChildren)
        {
            Scene& scene = g.m_s.scene;
            Item it;
            it.id   = nextItem++;
            it.uuid = scene.uuid(e);
            std::vector<PartOf> parts;
            const auto* inst = scene.registry().tryGet<ClassInstanceComponent>(e);
            if (inst && inst->cls.isValid() && inst->resolved)
            {
                it.cls  = inst->cls.id;
                it.keep = inst->resolved;
                it.range = it.keep->settings.networkRange;
                it.every = (std::max)(1u, static_cast<u32>(std::lround(g.m_options.sendRate / (std::max)(it.keep->settings.networkRate, 0.1f))));
                partsOfClass(it.keep->root, it.uuid, parts);
                it.ofClass = parts.size();
            }
            else parts.push_back({ it.uuid, nullptr });
            if (withChildren)
            {
                std::unordered_set<u64> have;
                for (const PartOf& p : parts) have.insert(p.uuid);
                const auto below = [&](auto&& self, EntityId x) -> void {
                    for (const EntityId c : scene.childrenOf(x))
                    {
                        if (scene.registry().has<PieceComponent>(c)) continue;  // T25.9: every computer has its own
                        if (!have.contains(scene.uuid(c)))
                        {
                            if (classOf(scene, c)) continue;  // an entity of its own
                            parts.push_back({ scene.uuid(c), nullptr });
                        }
                        self(self, c);
                    } };
                below(below, e);
            }
            it.streamed = [&] { for (EntityId p = e; scene.isValid(p); p = scene.parentOf(p)) if (scene.registry().has<StreamedComponent>(p)) return true; return false; }();
            for (const PartOf& p : parts)
            {
                Part& part = it.parts.emplace_back();
                part.uuid = p.uuid;
                part.e    = scene.findByUuid(p.uuid);
                part.valuesType = valuesTypeOf(p.node);
                if (!scene.isValid(part.e)) { part.gone = true; part.slowTick = pristine ? 0 : tick; continue; }
                itemOf[part.e.pack()] = it.id;
                const u32 now_ = pristine ? 0 : tick;
                part.pose  = poseOf(scene, part.e);
                part.scale = scene.transform(part.e).scale;
                part.parent = scene.isValid(scene.parentOf(part.e)) ? scene.uuid(scene.parentOf(part.e)) : 0;
                part.hangs = scene.registry().has<AttachToBoneComponent>(part.e);
                part.moves = scene.registry().has<CharacterControllerComponent>(part.e) || scene.registry().has<RigidBodyComponent>(part.e);
                part.poseTick = part.slowTick = now_;
                // Whoever makes one of the class has what the class says already.
                components(scene, part, now_, spawnedHere.contains(it.uuid) ? p.node : nullptr);
                for (u32 k = 0; k < kExtras; ++k) part.extraTick[k] = 0;
            }
            it.at = scene.transform(e).worldPosition;
            for (const Part& p : it.parts) it.newest = (std::max)({ it.newest, p.newest, p.poseTick, p.slowTick });
            items.emplace(it.id, std::move(it));
        }

        void components(Scene& scene, Part& part, u32 now_, const ClassNode* made)
        {
            for (usize i = 0; i <= sharedTypes().size(); ++i)
            {
                const TypeInfo* type = typeAt(i, part.valuesType);
                const void* object = type ? objectAt(scene, part.e, i) : nullptr;
                const auto at = std::find_if(part.components.begin(), part.components.end(), [&](const Component& c) { return c.index == i; });
                if (at != part.components.end())
                {
                    if (at->there != (object != nullptr))
                    {
                        at->there = object != nullptr;
                        at->tick = at->newest = part.newest = now_;
                        std::fill(at->ticks.begin(), at->ticks.end(), now_);
                    }
                    continue;
                }
                if (!object) continue;
                Component c;
                c.index = static_cast<u32>(i);
                c.there = true;
                if (i) c.copy = type->make();
                else c.values = reflect::DynamicObject(scene.registry().get<ClassInstanceComponent>(part.e).values.sharedType());
                c.ticks.assign(type->fields.size(), now_);
                const void* standard = nullptr;
                if (made) { if (i) { if (const auto* t = made->component(type)) standard = t->object.get(); } else if (made->values.type() == type) standard = made->values.data(); }
                c.tick = standard ? 0 : now_;
                for (usize f = 0; f < type->fields.size(); ++f)
                {
                    const FieldInfo& field = type->fields[f];
                    const u8* from = static_cast<const u8*>(object) + field.offset;
                    reflect::copyValue(field, static_cast<u8*>(c.object()) + field.offset, from);
                    if (standard && field.type != reflect::FieldType::Entity && reflect::equalValue(field, from, static_cast<const u8*>(standard) + field.offset)) c.ticks[f] = 0;
                    c.newest = (std::max)(c.newest, c.ticks[f]);
                }
                c.newest = (std::max)(c.newest, c.tick);
                part.newest = (std::max)(part.newest, c.newest);
                part.components.push_back(std::move(c));
            }
        }

        std::unordered_set<u64> spawnedHere;  // instances made while the network runs: exactly as their class says

        void removeItem(NetGame& g, Item& it)
        {
            for (const Part& p : it.parts) itemOf.erase(p.e.pack());
            spawnedHere.erase(it.uuid);
            const bool unloaded = it.streamed && !it.destroyed;
            for (const auto& p : peers)
                if (const auto k = p->known.find(it.id); k != p->known.end())
                {
                    if (k->second.has) away(g, *p, it.id, !unloaded);
                    p->known.erase(k);
                }
        }

        void away(NetGame& g, Peer& p, u32 item, bool forGood)
        {
            BitWriter w = message(Say::Away);
            w.bits(epoch, 8);
            w.bits(tick, 32);
            w.bits(timeMs(g), 32);
            w.number(item);
            w.flag(forGood);
            p.link.say(w.data());
        }

        void findItems(NetGame& g)
        {
            Scene& scene = g.m_s.scene;
            if (scene.revision() == revision && touched.empty()) return;
            revision = scene.revision();
            ecs::Registry& reg = scene.registry();
            for (auto it = items.begin(); it != items.end();)
            {
                if (scene.isValid(it->second.parts[0].e)) { ++it; continue; }
                removeItem(g, it->second);
                it = items.erase(it);
            }
            std::vector<std::pair<u32, EntityId>> found;
            const auto depth = [&](EntityId e) { u32 d = 0; for (e = scene.parentOf(e); scene.isValid(e); e = scene.parentOf(e)) ++d; return d; };
            reg.each<ClassInstanceComponent>([&](EntityId e, const ClassInstanceComponent& i) {
                if (!i.cls.isValid() || !i.resolved || i.resolved->settings.network == NetworkMode::Own || itemOf.contains(e.pack())) return;
                bool lives = !i.resolved->logic.empty() || reg.has<RigidBodyComponent>(e) || reg.has<CharacterControllerComponent>(e) || reg.has<BreakableComponent>(e);
                const auto look = [&](auto&& self, const ClassNode& n) -> void { lives |= n.cls && !n.cls->logic.empty(); for (const ClassNode& c : n.children) self(self, c); };
                look(look, i.resolved->root);
                if (lives) found.emplace_back(depth(e), e);
            });
            std::sort(found.begin(), found.end(), [&](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : scene.uuid(a.second) < scene.uuid(b.second); });
            for (const auto& [d, e] : found) if (!itemOf.contains(e.pack())) addItem(g, e, true);
            std::vector<EntityId> bodies;
            const auto alone = [&](EntityId e) { if (!itemOf.contains(e.pack()) && !reg.has<PieceComponent>(e)) if (const EntityClass* c = classAbove(scene, e); !c || c->settings.network != NetworkMode::Own) bodies.push_back(e); };
            reg.each<RigidBodyComponent>([&](EntityId e, const RigidBodyComponent& b) { if (b.bodyType == RigidBodyType::Dynamic) alone(e); });
            reg.each<BreakableComponent>([&](EntityId e, const BreakableComponent&) { if (const auto* b = reg.tryGet<RigidBodyComponent>(e); !b || b->bodyType != RigidBodyType::Dynamic) alone(e); });  // T25.9: a wall
            std::sort(bodies.begin(), bodies.end(), [&](EntityId a, EntityId b) { return scene.uuid(a) < scene.uuid(b); });
            for (const EntityId e : bodies) if (!itemOf.contains(e.pack())) addItem(g, e, true);
            for (const EntityId e : touched) if (scene.isValid(e) && !itemOf.contains(e.pack())) addItem(g, e, false);
            touched.clear();
        }

        // What is different from the last look.
        void look(NetGame& g, Item& it)
        {
            Scene& scene = g.m_s.scene;
            const bool presence = it.force || (tick / it.every) % 8 == it.id % 8;
            it.force = false;
            for (Part& p : it.parts)
            {
                if (p.gone) continue;
                if (!scene.isValid(p.e)) { itemOf.erase(p.e.pack()); p.gone = true; p.slowTick = p.newest = tick; continue; }
                const TransformComponent& t = scene.transform(p.e);
                if (!p.hangs)
                    if (const Pose now_ = poseOf(scene, p.e); !now_.same(p.pose)) { p.pose = now_; p.poseTick = p.newest = tick; }
                const EntityId parent = scene.parentOf(p.e);
                const u64 above = scene.isValid(parent) ? scene.uuid(parent) : 0;
                if (above != p.parent || !(t.scale.x == p.scale.x && t.scale.y == p.scale.y && t.scale.z == p.scale.z)) { p.parent = above; p.scale = t.scale; p.slowTick = p.newest = tick; }
                if (presence)
                {
                    components(scene, p, tick, nullptr);
                    p.moves = scene.registry().has<CharacterControllerComponent>(p.e) || scene.registry().has<RigidBodyComponent>(p.e);
                    p.hangs = scene.registry().has<AttachToBoneComponent>(p.e);
                }
                for (Component& c : p.components)
                {
                    if (!c.there) continue;
                    const void* object = objectAt(scene, p.e, c.index);
                    if (!object) { it.force = true; continue; }
                    const TypeInfo& type = *typeAt(c.index, p.valuesType);
                    for (usize f = 0; f < type.fields.size(); ++f)
                    {
                        const FieldInfo& field = type.fields[f];
                        const u8* from = static_cast<const u8*>(object) + field.offset;
                        u8* to = static_cast<u8*>(c.object()) + field.offset;
                        if (reflect::equalValue(field, from, to)) continue;
                        reflect::copyValue(field, to, from);
                        c.ticks[f] = c.newest = p.newest = tick;
                    }
                }
                for (u32 k = 0; k < kExtras; ++k)
                {
                    BitWriter w;
                    if (!writeExtra(k, scene, p.e, static_cast<f64>(timeMs(g)) * 0.001, w)) continue;
                    if (!p.extra[k].empty() && sameExtra(k, p.extra[k], w.data())) continue;
                    p.extra[k] = w.data();
                    p.extraTick[k] = p.newest = tick;
                }
            }
            it.at = scene.transform(it.parts[0].e).worldPosition;
            for (const Part& p : it.parts) it.newest = (std::max)(it.newest, p.newest);
        }

        // All that changed after `from`.
        static void write(BitWriter& w, Item& it, u32 from, const DVec3& near_)
        {
            const bool full = from == 0;
            w.flag(full);
            if (full)
            {
                w.bits(it.uuid, 64);
                w.bits(it.cls, 64);
                w.flag(it.streamed);
                w.number(it.parts.size() - it.ofClass);
                for (usize i = it.ofClass; i < it.parts.size(); ++i) w.bits(it.parts[i].uuid, 64);
            }
            for (usize i = 0; i < it.parts.size(); ++i)
            {
                Part& p = it.parts[i];
                if (p.newest <= from && p.poseTick <= from && p.slowTick <= from && !(full && i == 0)) continue;
                w.flag(true);
                w.number(i);
                const bool pose = !p.gone && !p.hangs && (p.poseTick > from || (full && i == 0));
                w.flag(pose);
                if (pose) { w.flag(p.parent != 0); writePose(w, p.pose, p.parent ? DVec3{} : near_, p.moves); }
                w.flag(p.slowTick > from);
                if (p.slowTick > from) { w.flag(p.gone); if (!p.gone) { w.bits(p.parent, 64); w.vec(p.scale); } }
                for (Component& c : p.components)
                {
                    if (c.newest <= from) continue;
                    w.flag(true);
                    w.number(c.index);
                    w.flag(c.there);
                    if (!c.there) continue;
                    const TypeInfo& type = *typeAt(c.index, p.valuesType);
                    for (usize f = 0; f < type.fields.size(); ++f)
                    {
                        w.flag(c.ticks[f] > from);
                        if (c.ticks[f] > from) writeValue(w, type.fields[f], static_cast<const u8*>(c.object()) + type.fields[f].offset);
                    }
                }
                w.flag(false);
                for (u32 k = 0; k < kExtras; ++k)
                {
                    const bool any = p.extraTick[k] > from;
                    w.flag(any);
                    if (any) { w.number(p.extra[k].size()); w.bytes(p.extra[k]); }
                }
            }
            w.flag(false);
        }

        // ---- time ----
        [[nodiscard]] u32 timeMs(const NetGame& g) const { return static_cast<u32>((g.now() - started) * 1000.0); }

        // ---- players ----
        [[nodiscard]] Peer* find(const Address& a, u32 token) { for (const auto& p : peers) if (p->address == a && (token == 0 || p->token == token)) return p.get(); return nullptr; }

        void openLevel(NetGame& g, Peer& p)
        {
            p.ready = false;
            p.known.clear();
            p.sent.clear();
            p.events.clear();
            p.commands.clear();
            p.queued = p.done = 0;
            p.character = {};
            p.made = false;
            p.allFacts = true;
            BitWriter w = message(Say::Level);
            w.bits(epoch, 8);
            w.text(g.m_session.level());
            p.link.say(w.data());
        }

        void giveCharacter(NetGame& g, Peer& p)
        {
            Scene& scene = g.m_s.scene;
            ecs::Registry& reg = scene.registry();
            EntityId found{}, hosts{};
            reg.each<CharacterControllerComponent>([&](EntityId e, const CharacterControllerComponent& cc) {
                if (!cc.enablePlayerInput) return;
                if (cc.player == p.number && !scene.isValid(found)) found = e;
                if (cc.player == 0 && !scene.isValid(hosts)) hosts = e;
            });
            if (!scene.isValid(found) && !p.made)
            {
                p.made = true;  // once: what becomes of it is the game's business
                u64 cls = 0;
                if (!g.playerClass.empty()) cls = g.m_s.assets.resolve(g.playerClass, reflect::AssetKind::Class);
                else if (const auto* i = scene.isValid(hosts) ? reg.tryGet<ClassInstanceComponent>(hosts) : nullptr) cls = i->cls.id;
                if (!cls) { ACH_LOG_WARN("Net", "There is no character for player {}: the one of the first player has no class, and the level has none with this number.", p.number + 1); return; }
                std::vector<EntityId> starts;
                reg.each<ClassInstanceComponent>([&](EntityId e, const ClassInstanceComponent& i) { for (const EntityClass* c = i.resolved.get(); c; c = c->parent.get()) if (c->name == "PlayerStart") { starts.push_back(e); break; } });
                std::sort(starts.begin(), starts.end(), [&](EntityId a, EntityId b) { return scene.uuid(a) < scene.uuid(b); });
                DVec3 at{ 0, 0, 0 };
                Quat turn{};
                if (starts.size() > 1 || (!starts.empty() && !scene.isValid(hosts)))
                {
                    const TransformComponent& t = scene.transform(starts[static_cast<usize>(p.number) % starts.size()]);
                    at = t.worldPosition; turn = t.rotation;
                }
                else if (scene.isValid(hosts))
                {
                    const TransformComponent& t = scene.transform(hosts);
                    const f32 side = 1.6f * static_cast<f32>((p.number + 1) / 2) * (p.number % 2 ? 1.0f : -1.0f);
                    at = t.position + DVec3(t.rotation.rotate({ side, 0.05f, 0 }));
                    turn = t.rotation;
                }
                found = g.m_s.entities.spawn(cls, at, turn);
                if (!scene.isValid(found) || !reg.has<CharacterControllerComponent>(found)) { ACH_LOG_WARN("Net", "The class for the character of player {} has no Character Controller.", p.number + 1); return; }
                auto& cc = reg.get<CharacterControllerComponent>(found);
                cc.player = p.number;
                cc.enablePlayerInput = true;
                spawned.push_back(found);
            }
            if (!scene.isValid(found)) return;
            p.character = found;
            if (!reg.has<NetworkComponent>(found)) reg.emplace<NetworkComponent>(found);
            reg.get<NetworkComponent>(found).role = NetworkComponent::Role::Driven;
        }
        std::vector<EntityId> spawned;  // characters of players

        void drop(NetGame& g, usize i, const std::string& why)
        {
            Peer& p = *peers[i];
            BitWriter w = head(Kind::Bye);
            w.bits(p.token, 32);
            w.text(why);
            for (u32 k = 0; k < 3; ++k) g.m_wire->send(p.address, w.data());
            if (g.m_s.scene.isValid(p.character))
            {
                if (std::find(spawned.begin(), spawned.end(), p.character) != spawned.end()) g.m_s.entities.destroy(p.character);
                else g.m_s.scene.registry().remove<NetworkComponent>(p.character);
            }
            g.say(std::format("{} is gone ({})", p.name, why));
            peers.erase(peers.begin() + static_cast<std::ptrdiff_t>(i));
            playersTold = 0.0;
        }

        // Runs what a player did. No faster than time goes by here, whatever the other computer says.
        void walk(NetGame& g, Peer& p, f32 dt)
        {
            Scene& scene = g.m_s.scene;
            const platform::InputMap& map = g.m_session.project.input;
            if (!scene.isValid(p.character)) giveCharacter(g, p);
            p.actions.map = &map;
            std::fill(p.actions.pressed.begin(), p.actions.pressed.end(), u8{ 0 });
            f64 waiting = -p.credit;
            for (const Command& c : p.commands) waiting += c.dt;
            constexpr f64 kWanted = 0.030;
            const f64 speed = p.commands.empty() ? 1.0 : std::clamp(1.0 + (waiting - kWanted) * 2.0, 0.92, 1.25);
            p.credit += dt * speed;
            if (waiting > 0.25) p.credit += waiting - 0.25;  // it was away for a moment: no use to stay behind
            bool any = false;
            while (!p.commands.empty() && p.credit >= p.commands.front().dt - 1e-6)
            {
                const Command c = std::move(p.commands.front());
                p.commands.pop_front();
                p.credit -= c.dt;
                p.done = c.number;
                any = true;
                if (p.actions.pressed.size() == c.pressed.size()) for (usize i = 0; i < c.pressed.size(); ++i) p.actions.pressed[i] |= c.pressed[i];
                else p.actions.pressed = c.pressed;
                p.actions.held = c.held;
                p.actions.way  = c.way;
                p.forward = c.forward();
                p.input.given = &p.actions;
                p.input.map   = &map;
                if (!scene.isValid(p.character)) continue;
                // One that is pressed in this command only counts for this command's step.
                platform::GivenActions one{ &map, c.held, c.pressed, c.way };
                InputState step;
                step.given = &one;
                step.map   = &map;
                turnBody(scene, p.character, c.yaw);
                g.m_s.physics.moveCharacter(scene, p.character, c.dt, &step, p.forward, false);
            }
            if (p.commands.empty()) p.credit = (std::min)(p.credit, 0.0);
            if (any) { p.idle = 0.0; return; }
            p.idle += dt;
            if (dt > 0.0f && p.idle > 0.1) ++g.m_stats.commandsLate;
            if (p.idle > 0.35 && scene.isValid(p.character))  // nothing to hear: it stands, or falls, or lies
            {
                std::fill(p.actions.held.begin(), p.actions.held.end(), u8{ 0 });
                std::fill(p.actions.way.begin(), p.actions.way.end(), Vec2{});
                p.input.given = &p.actions;
                p.input.map   = &map;
                g.m_s.physics.moveCharacter(scene, p.character, dt, &p.input, p.forward, false);
            }
        }

        void hear(NetGame& g, Peer& p, BitReader& r)
        {
            if (r.left() < 40) return;  // only an answer
            const platform::InputMap& map = g.m_session.project.input;
            const u32 first = static_cast<u32>(r.bits(32)), count = static_cast<u32>(r.bits(8));
            Command before;
            for (u32 i = 0; i < count && r.ok(); ++i)
            {
                Command c = readCommand(r, map, i ? &before : nullptr);
                if (!r.ok()) return;
                c.number = first + i;
                before = c;
                if (c.number <= p.queued || !p.ready || p.commands.size() > 600) continue;
                p.queued = c.number;
                p.commands.push_back(std::move(c));
            }
        }

        void listen(NetGame& g, Peer& p, const std::vector<u8>& bytes)
        {
            Scene& scene = g.m_s.scene;
            BitReader r(bytes);
            switch (static_cast<Say>(r.bits(8)))
            {
            case Say::Ready:
            {
                if (static_cast<u8>(r.bits(8)) != epoch || p.ready) return;
                p.ready = true;
                findItems(g);
                BitWriter w = message(Say::Census);  // what is not among these is gone
                w.bits(epoch, 8);
                w.number(items.size());
                for (const auto& [id, it] : items) w.bits(it.uuid, 64);
                p.link.say(w.data());
                giveCharacter(g, p);
                g.say(std::format("{} plays", p.name));
                break;
            }
            case Say::Got:  if (const auto k = p.known.find(static_cast<u32>(r.number())); k != p.known.end()) k->second.wait = false; break;
            case Say::Want: if (const auto k = p.known.find(static_cast<u32>(r.number())); k != p.known.end()) k->second.sent = 0; break;
            case Say::Tell:
            {
                const std::string name = r.text(256);
                const EntityId to = scene.findByUuid(r.bits(64));
                entity::Message m;
                for (entity::MessageValue& v : m.values) v = readMessage(r, static_cast<usize>(r.bits(4)));
                const EntityClass* c = scene.isValid(to) ? classAbove(scene, to) : nullptr;
                if (!r.ok() || !c || !listed(c->settings.networkMessages, name)) { ACH_LOG_WARN("Net", "{} sent the message '{}', which nobody else may send there.", p.name, name); return; }
                m.type = g.m_s.entities.declareMessage(name);
                m.from = p.character;
                m.to   = to;
                g.m_s.entities.send(std::move(m));
                ++g.m_stats.messages;
                break;
            }
            default: break;
            }
        }

        void tellFacts(NetGame& g, Peer& p)
        {
            const game::Facts& facts = g.m_s.entities.facts;
            if (!p.allFacts && p.facts == facts.revision()) return;
            std::vector<std::string> names;
            if (p.allFacts || !facts.changedSince(p.facts, [&](const std::string& n) { names.push_back(n); }))
            {
                names.clear();
                for (const auto& [n, f] : facts.all()) names.push_back(n);
            }
            std::sort(names.begin(), names.end());
            names.erase(std::unique(names.begin(), names.end()), names.end());
            std::erase_if(names, [&](const std::string& n) { return n.starts_with("my.") || !facts.find(n); });
            p.allFacts = false;
            p.facts    = facts.revision();
            if (names.empty()) return;
            BitWriter w = message(Say::Facts);
            w.number(names.size());
            for (const std::string& n : names) { w.text(n); writeFact(w, *facts.find(n)); }
            p.link.say(w.data());
        }

        // ---- a round ----
        void sendTo(NetGame& g, Peer& p, f64 now_)
        {
            Scene& scene = g.m_s.scene;
            const bool alive = scene.isValid(p.character);
            const DVec3 eye = alive ? scene.transform(p.character).worldPosition : DVec3{};
            const auto roundTo = [](f64 v) { return std::round(v / 64.0) * 64.0; };
            const DVec3 near_{ roundTo(eye.x), roundTo(eye.y), roundTo(eye.z) };

            struct Due { f32 weight; Item* item; Known* known; };
            static thread_local std::vector<Due> due;
            due.clear();
            const u32 own = alive ? [&] { const auto i = itemOf.find(p.character.pack()); return i == itemOf.end() ? 0u : i->second; }() : 0u;
            for (auto& [id, it] : items)
            {
                Known& k = p.known[id];
                const f32 far_ = alive ? (it.at - eye).toFloat().length() : 0.0f;
                if (it.range > 0.0f && far_ > it.range * (k.has ? 1.1f : 1.0f) && id != own)
                {
                    if (k.has) { away(g, p, id, false); k = {}; }
                    continue;
                }
                if (k.wait || it.newest <= k.sent) continue;
                due.push_back({ (id == own ? 1e6f : 1.0f / (4.0f + far_)) * static_cast<f32>(tick - k.last + 1), &it, &k });
            }
            std::sort(due.begin(), due.end(), [](const Due& a, const Due& b) { return a.weight != b.weight ? a.weight > b.weight : a.item->id < b.item->id; });
            g.m_stats.sentNow += static_cast<u32>(due.size());

            usize next = 0;
            BitWriter record;
            for (u32 n = 0; n < kPacketsPerRound; ++n)
            {
                if (n > 0 && next >= due.size() && p.events.empty()) break;
                const usize room = p.link.room() - 9;  // the head of all packets before it
                Sent sent;
                BitWriter w;
                w.flag(true);  // a round of the server
                w.bits(epoch, 8);
                w.bits(tick, 32);
                w.bits(timeMs(g), 32);
                w.real64(scene.playTime());
                w.flag(scene.timeScale() != 1.0f);
                if (scene.timeScale() != 1.0f) w.real(scene.timeScale());
                for (const f64 v : { near_.x, near_.y, near_.z }) w.whole(std::llround(v / 64.0));
                const bool walks = n == 0 && alive && scene.registry().has<CharacterControllerComponent>(p.character);
                w.flag(walks);
                if (walks) { w.bits(p.done, 32); writeWalk(w, walkOf(scene, p.character)); }
                while (!p.events.empty())
                {
                    Event& e = p.events.front();
                    if (e.until > 0.0 && e.until < now_) { p.events.erase(p.events.begin()); continue; }
                    if (w.size() + e.bytes.size() + 6 > room) break;
                    w.flag(true);
                    w.number(e.bytes.size());
                    w.bytes(e.bytes);
                    sent.events.push_back(std::move(e));
                    p.events.erase(p.events.begin());
                }
                w.flag(false);
                for (; next < due.size(); ++next)
                {
                    Due& d = due[next];
                    record.clear();
                    write(record, *d.item, d.known->sent, near_);
                    if (record.size() + 80 > kMostPacket - 40)  // too big for any packet: with the stream, and nothing more of it until it is there
                    {
                        BitWriter m = message(Say::Item);
                        m.bits(epoch, 8);
                        m.bits(tick, 32);
                        m.bits(timeMs(g), 32);
                        for (const f64 v : { near_.x, near_.y, near_.z }) m.whole(std::llround(v / 64.0));
                        m.number(d.item->id);
                        m.append(record);
                        p.link.say(m.data());
                        d.known->wait = true;
                        d.known->has  = true;
                        d.known->sent = d.known->last = tick;
                        continue;
                    }
                    if (w.size() + record.size() + 12 > room) break;
                    w.flag(true);
                    w.number(d.item->id);
                    w.number(record.size());
                    w.bytes(record.data());
                    sent.items.emplace_back(d.item->id, d.known->sent);
                    d.known->has  = true;
                    d.known->sent = d.known->last = tick;
                }
                w.flag(false);
                u32 number = 0;
                g.sendData(p.address, p.token, p.link, w.data(), &number);
                p.sent.emplace(number, std::move(sent));
            }
            for (u32 i = 0; i < 8 && p.link.wantsToSpeak(now_); ++i) g.sendData(p.address, p.token, p.link, {}, nullptr);
        }

        void round(NetGame& g, f64 now_)
        {
            ++tick;
            findItems(g);
            g.m_stats.shared  = static_cast<u32>(items.size());
            g.m_stats.sentNow = 0;
            const entity::EntityRuntime& rt = g.m_s.entities;
            for (auto& [id, it] : items)
            {
                if (tick % it.every != id % it.every && !it.force) continue;
                const Part& root = it.parts[0];
                const auto* rb = g.m_s.scene.registry().tryGet<RigidBodyComponent>(root.e);
                const bool rests = !it.force && (rt.asleep(root.e) || (!it.cls && it.parts.size() == 1)) && (!rb || rb->sleeping) && !g.m_s.scene.registry().has<CharacterControllerComponent>(root.e);
                if (rests && (tick / it.every) % 16 != id % 16) continue;
                look(g, it);
            }
            for (const auto& p : peers)
            {
                if (!p->ready) continue;
                tellFacts(g, *p);
                sendTo(g, *p, now_);
            }
            if (now_ - playersTold > 1.0)
            {
                playersTold = now_;
                BitWriter w = message(Say::Players);
                const std::vector<NetPlayer> all = g.players();
                w.number(all.size());
                for (const NetPlayer& q : all) { w.bits(static_cast<u32>(q.number), 8); w.text(q.name); w.real(q.pingMs); }
                for (const auto& p : peers) if (p->link.stats().waiting < 4096) p->link.say(w.data());
            }
        }

        void event(NetGame& g, const BitWriter& w, bool must, i32 onlyPlayer, u32 near_)
        {
            ++g.m_stats.events;
            for (const auto& p : peers)
            {
                if (!p->ready || (onlyPlayer >= 0 && p->number != onlyPlayer)) continue;
                if (near_ && !must) { const auto k = p->known.find(near_); if (k == p->known.end() || !k->second.has) continue; }
                BitWriter e;
                e.bits(timeMs(g), 32);
                e.append(w);
                evenOut(e);
                if (!must && e.size() < 700) { p->events.push_back({ e.data(), g.now() + 0.5 }); continue; }
                if (!must) continue;
                BitWriter m = message(Say::Event);
                m.bits(epoch, 8);
                m.append(e);
                p->link.say(m.data());
            }
        }
    };

    // =====================================================================================
    // Everybody else
    // =====================================================================================
    struct NetGame::Client
    {
        struct Track { std::deque<std::pair<f64, Pose>> poses; bool moves{ false }, settled{ false }; u32 tick{ 0 }; };
        struct Seen { std::vector<u32> ticks; u32 there{ 0 }; };
        struct Part
        {
            u64 uuid{ 0 };
            const TypeInfo* valuesType{ nullptr };
            EntityId e{};
            Track track;
            std::unordered_map<u32, Seen> components;
            std::array<u32, kExtras> extraTick{};
            u32 slowTick{ 0 };
        };
        struct Item
        {
            u32 id{ 0 };
            u64 uuid{ 0 }, cls{ 0 };
            std::shared_ptr<const EntityClass> keep;
            std::vector<Part> parts;
            bool bound{ false }, streamed{ false }, made{ false }, missing{ false }, whole{ false };
        };
        struct Round { f64 time; u32 tick; std::vector<u8> bytes; bool one; };  // one: a single entity that came with the stream
        struct Step { Command command; Walk after; };

        Address server;
        u64 salt{ 0 }, cookie{ 0 };
        u32 token{ 0 };
        Link link;
        f64 lastAsk{ -10.0 }, asking{ 0.0 };
        u8 epoch{ 0 };
        std::string level;
        bool levelWanted{ false }, joined{ false };
        bool opened{ false };  // this level is there: rounds count from now on, also those that overtake the first messages
        std::vector<NetPlayer> players;
        std::unordered_map<u32, Item> items;
        std::unordered_map<u32, u32> gone;      // the tick after which nothing of it counts any more
        std::deque<Round> rounds;
        std::vector<std::pair<f64, std::vector<u8>>> events;
        std::vector<std::pair<f64, std::vector<u8>>> aways;
        u64 revision{ 0 };

        // ---- time: of the server, and the moment that is shown ----
        bool timed{ false };
        f64 offset{ 0.0 }, spread{ 0.01 }, show{ 0.0 };
        f64 newest{ 0.0 }, playAt{ 0.0 };       // time of the last round, and the play time then
        f32 timeScale{ 1.0f };
        f64 interval{ 1.0 / 30.0 };

        // ---- the own character ----
        EntityId own{};
        u32 ownItem{ 0 };
        std::deque<Step> steps;
        std::deque<Command> unsent;             // not yet known to have arrived
        std::unordered_map<u32, u32> commandIn;  // packet -> newest command in it
        u32 number{ 0 };
        f64 lastSend{ 0.0 };
        Vec3 slip{};                            // what is shown minus where it is
        Vec3 shownSlip{};
        std::unordered_map<const TypeInfo*, std::shared_ptr<void>> scratch;
        std::unordered_map<const TypeInfo*, reflect::DynamicObject> scratchValues;

        void clearLevel()
        {
            items.clear(); gone.clear(); rounds.clear(); events.clear(); aways.clear(); steps.clear(); unsent.clear(); commandIn.clear();
            own = {}; ownItem = 0; slip = shownSlip = {}; revision = 0;
        }

        void* scratchOf(const TypeInfo* type, usize index, const Item& it, usize part)
        {
            if (index) { auto& s = scratch[type]; if (!s) s = type->make(); return s.get(); }
            auto at = scratchValues.find(type);
            if (at == scratchValues.end())
            {
                std::vector<PartOf> parts;
                partsOfClass(it.keep->root, it.uuid, parts);
                at = scratchValues.emplace(type, reflect::DynamicObject(parts[part].node->values.sharedType())).first;
            }
            return at->second.data();
        }

        void bind(NetGame& g, Item& it, const Pose* at)
        {
            Scene& scene = g.m_s.scene;
            ecs::Registry& reg = scene.registry();
            EntityId root = scene.findByUuid(it.uuid);
            it.missing = false;
            if (!scene.isValid(root) && it.cls && !it.streamed)
            {
                root = g.m_s.assets.classLibrary().spawn(scene, it.cls, at ? at->position : DVec3{}, at ? at->rotation : Quat::identity(), ecs::kNullEntity, it.uuid);
                if (scene.isValid(root)) scene.updateTree(root);
                it.made = true;
            }
            if (!scene.isValid(root)) { it.missing = true; return; }
            for (Part& p : it.parts)
            {
                p.e = scene.findByUuid(p.uuid);
                if (!scene.isValid(p.e)) continue;
                if (!reg.has<NetworkComponent>(p.e)) reg.emplace<NetworkComponent>(p.e);
                NetworkComponent& n = reg.get<NetworkComponent>(p.e);
                n = {};
                n.item = it.id;
                if (auto* rb = reg.tryGet<RigidBodyComponent>(p.e)) rb->bodyType = RigidBodyType::Kinematic;
            }
            it.bound = true;
        }

        void drop(NetGame& g, u32 id, bool forGood)
        {
            const auto at = items.find(id);
            if (at == items.end()) return;
            Scene& scene = g.m_s.scene;
            Item& it = at->second;
            if (it.bound && (forGood || it.made)) { if (const EntityId e = scene.findByUuid(it.uuid); scene.isValid(e)) g.m_s.entities.destroy(e); }
            if (id == ownItem) { own = {}; ownItem = 0; }
            items.erase(at);
        }

        // One record. `early`: as soon as it is here; otherwise when its moment has come.
        bool read(NetGame& g, u32 id, u32 tick, f64 time, const DVec3& near_, BitReader& r, bool early)
        {
            Scene& scene = g.m_s.scene;
            const bool full = r.flag();
            if (const auto x = gone.find(id); x != gone.end() && tick <= x->second) return false;
            Item* it = nullptr;
            if (const auto at = items.find(id); at != items.end()) it = &at->second;
            if (full)
            {
                const u64 uuid = r.bits(64), cls = r.bits(64);
                const bool streamed = r.flag();
                const u64 more = r.number();
                if (!r.ok() || more * 64 > r.left()) return false;
                std::vector<u64> extra;
                for (u64 i = 0; i < more; ++i) extra.push_back(r.bits(64));
                if (!it)
                {
                    Item n;
                    n.id = id; n.uuid = uuid; n.cls = cls; n.streamed = streamed; n.whole = true;
                    if (cls)
                    {
                        n.keep = g.m_s.assets.classLibrary().find(cls);
                        if (!n.keep) { ACH_LOG_WARN("Net", "The server has something of a class that is not here ({}).", g.m_s.assets.pathOf(cls)); return false; }
                        std::vector<PartOf> parts;
                        partsOfClass(n.keep->root, uuid, parts);
                        for (const PartOf& p : parts) { Part& q = n.parts.emplace_back(); q.uuid = p.uuid; q.valuesType = valuesTypeOf(p.node); }
                    }
                    for (const u64 u : extra) n.parts.emplace_back().uuid = u;
                    it = &items.emplace(id, std::move(n)).first->second;
                }
            }
            if (!it) return false;
            const bool mine = id == ownItem && ownItem != 0;
            const bool apply = mine || !early;  // twice for the own one: before it was known to be that, it may not have been applied
            Pose first;
            bool hasFirst = false;
            const f64 shownAt = mine ? newest : show;
            while (r.flag() && r.ok())
            {
                const usize index = static_cast<usize>(r.number());
                if (index >= it->parts.size()) return false;
                Part& p = it->parts[index];
                if (r.flag())
                {
                    bool moves = false;
                    const Pose pose = readPose(r, r.flag() ? DVec3{} : near_, moves);  // hangs on something: its place there
                    if (!r.ok()) return false;
                    if (index == 0) { first = pose; hasFirst = true; }
                    if (early && tick > p.track.tick)
                    {
                        auto& q = p.track.poses;
                        // It stood still until just now.
                        if (!q.empty() && time - q.back().first > interval * 2.5) q.emplace_back(time - interval, q.back().second);
                        q.emplace_back(time, pose);
                        p.track.tick = tick;
                        p.track.moves = moves;
                        p.track.settled = false;
                        while (q.size() > 64) q.pop_front();
                    }
                }
                if (apply && !it->bound) { bind(g, *it, hasFirst ? &first : it->parts[0].track.poses.empty() ? nullptr : &it->parts[0].track.poses.back().second); if (!it->bound) return true; }
                const bool here = apply && it->bound && scene.isValid(p.e);
                if (r.flag())
                {
                    const bool dead = r.flag();
                    const u64 parent = dead ? 0 : r.bits(64);
                    const Vec3 scale = dead ? Vec3{} : r.vec();
                    if (!r.ok()) return false;
                    if (here && tick > p.slowTick)
                    {
                        p.slowTick = tick;
                        if (dead) { g.m_s.entities.destroy(p.e); p.e = {}; }
                        else
                        {
                            scene.transform(p.e).scale = scale;
                            const EntityId above = parent ? scene.findByUuid(parent) : ecs::kNullEntity, now_ = scene.parentOf(p.e);
                            if (above != now_ && (!parent || scene.isValid(above)) && !scene.isAncestor(p.e, above)) { scene.setParent(p.e, above, false); p.track.settled = false; }
                        }
                    }
                }
                while (r.flag() && r.ok())
                {
                    const u32 c = static_cast<u32>(r.number());
                    const TypeInfo* type = typeAt(c, p.valuesType);
                    if (!type) return false;
                    const bool there = r.flag();
                    Seen* seen = nullptr;
                    void* object = nullptr;
                    if (here)
                    {
                        seen = &p.components[c];
                        if (seen->ticks.empty()) seen->ticks.resize(type->fields.size());
                        object = objectAt(scene, p.e, c);
                        if (tick > seen->there && there != (object != nullptr) && c > 0)
                        {
                            if (there) object = type->add(scene.registry(), p.e);
                            else { type->remove(scene.registry(), p.e); object = nullptr; }
                            scene.touch();
                        }
                        seen->there = (std::max)(seen->there, tick);
                    }
                    if (!there) continue;
                    void* aside = scratchOf(type, c, *it, index);
                    for (usize f = 0; f < type->fields.size(); ++f)
                    {
                        if (!r.flag()) continue;
                        const FieldInfo& field = type->fields[f];
                        const bool take = object && tick > seen->ticks[f] && !(mine && g.m_options.predict && type->name == "CharacterController" && (field.name == "swimming" || field.name == "seated"));  // these come with its movement
                        readValue(r, field, static_cast<u8*>(aside) + field.offset);
                        if (!r.ok()) return false;
                        if (!take) continue;
                        seen->ticks[f] = tick;
                        reflect::copyValue(field, static_cast<u8*>(object) + field.offset, static_cast<u8*>(aside) + field.offset);
                    }
                    if (object && type->name == "RigidBody") static_cast<RigidBodyComponent*>(object)->bodyType = RigidBodyType::Kinematic;
                }
                for (u32 k = 0; k < kExtras; ++k)
                {
                    if (!r.flag()) continue;
                    const u64 n = r.number();
                    if (n > 65536) return false;
                    const std::vector<u8> bytes = r.bytes(static_cast<usize>(n));
                    if (!r.ok()) return false;
                    if (!here || tick <= p.extraTick[k]) continue;
                    p.extraTick[k] = tick;
                    BitReader inner(bytes);
                    readExtra(k, scene, g.m_s.assets, p.e, shownAt, inner);
                }
            }
            if (apply && !it->bound) bind(g, *it, hasFirst ? &first : it->parts[0].track.poses.empty() ? nullptr : &it->parts[0].track.poses.back().second);
            return r.ok();
        }

        [[nodiscard]] static DVec3 nearOf(BitReader& r) { DVec3 v; v.x = static_cast<f64>(r.whole()) * 64.0; v.y = static_cast<f64>(r.whole()) * 64.0; v.z = static_cast<f64>(r.whole()) * 64.0; return v; }

        void clockIn(f64 now_, f64 time)
        {
            const f64 o = time - now_;
            if (!timed || std::abs(o - offset) > 1.0) { timed = true; offset = o; spread = 0.01; show = time - 0.1; return; }
            spread += (std::abs(o - offset) - spread) * 0.05;
            offset += (o - offset) * 0.05;
        }

        // A round as it comes in. Second look: `early` is false.
        void round(NetGame& g, f64 now_, const std::vector<u8>& bytes, bool early)
        {
            BitReader r(bytes);
            if (!r.flag() || static_cast<u8>(r.bits(8)) != epoch) return;
            const u32 tick = static_cast<u32>(r.bits(32));
            const f64 time = static_cast<f64>(r.bits(32)) * 0.001, play = r.real64();
            const f32 scale = r.flag() ? r.real() : 1.0f;
            const DVec3 near_ = nearOf(r);
            if (!r.ok()) return;
            if (early)
            {
                clockIn(now_, time);
                if (time >= newest) { newest = time; playAt = play; timeScale = scale; }
            }
            if (r.flag())
            {
                const u32 done = static_cast<u32>(r.bits(32));
                const Walk w = readWalk(r);
                if (!r.ok()) return;
                if (early) correct(g, done, w);
            }
            while (r.flag() && r.ok())
            {
                const u64 n = r.number();
                if (n > 2000) return;
                std::vector<u8> e = r.bytes(static_cast<usize>(n));
                if (early && r.ok()) { BitReader t(e); const f64 at = static_cast<f64>(t.bits(32)) * 0.001; events.emplace_back(at, std::move(e)); }
            }
            while (r.flag() && r.ok())
            {
                const u32 id = static_cast<u32>(r.number());
                const u64 n = r.number();
                if (n > 2000) return;
                const std::vector<u8> record = r.bytes(static_cast<usize>(n));
                if (!r.ok()) return;
                BitReader inner(record);
                (void)read(g, id, tick, time, near_, inner, early);
            }
            if (early) rounds.push_back({ time, tick, bytes, false });
        }

        void single(NetGame& g, const std::vector<u8>& bytes, bool early)
        {
            BitReader r(bytes);
            (void)r.bits(8);
            if (static_cast<u8>(r.bits(8)) != epoch) return;
            const u32 tick = static_cast<u32>(r.bits(32));
            const f64 time = static_cast<f64>(r.bits(32)) * 0.001;
            const DVec3 near_ = nearOf(r);
            const u32 id = static_cast<u32>(r.number());
            if (!r.ok()) return;
            (void)read(g, id, tick, time, near_, r, early);
            if (!early) return;
            rounds.push_back({ time, tick, bytes, true });
            BitWriter w = message(Say::Got);
            w.number(id);
            link.say(w.data());
        }

        // ---- the own character ----
        void correct(NetGame& g, u32 done, const Walk& says)
        {
            Scene& scene = g.m_s.scene;
            if (!scene.isValid(own) || !scene.registry().has<CharacterControllerComponent>(own)) return;
            while (!steps.empty() && steps.front().command.number < done) steps.pop_front();
            const bool known = !steps.empty() && steps.front().command.number == done;
            Walk want = says;
            if (known || !g.m_options.predict)
            {
                const Walk had = known ? steps.front().after : walkOf(scene, own);
                if (known) steps.pop_front();
                // On something that moves the place on it counts: here it is shown a little earlier than at the server.
                f32 off = (says.position - had.position).toFloat().length();
                if (says.ground && scene.isValid(scene.findByUuid(says.ground)))
                {
                    const TransformComponent& t = scene.transform(scene.findByUuid(says.ground));
                    want.position = t.worldPosition + DVec3(t.world.transformVector({ 1, 0, 0 }).normalized() * says.groundOffset.x + t.world.transformVector({ 0, 1, 0 }).normalized() * says.groundOffset.y + t.world.transformVector({ 0, 0, 1 }).normalized() * says.groundOffset.z);
                    if (had.ground == says.ground) off = (says.groundOffset - had.groundOffset).length();
                }
                const auto turned = [](const Quat& a, const Quat& b) { return 1.0f - std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w); };
                const bool same = off < 0.02f && (says.velocity - had.velocity).lengthSq() < 0.15f * 0.15f && turned(says.rotation, had.rotation) < 2e-4f && says.rooted == had.rooted && says.seated == had.seated
                    && says.facing == had.facing && (!says.facing || std::abs(std::remainder(says.faceYaw - had.faceYaw, kTwoPi)) < 0.03f) && std::abs(says.dashLeft - had.dashLeft) < 0.02f && (says.down > 0.0f) == (had.down > 0.0f);
                if (same && g.m_options.predict) return;
                ++g.m_stats.corrected;
                g.m_stats.correctedBy += (off - g.m_stats.correctedBy) * 0.1f;
                g.m_stats.worstCorrection = (std::max)(g.m_stats.worstCorrection, off);
            }
            const DVec3 before = scene.transform(own).position;
            auto& net = scene.registry().get<NetworkComponent>(own);
            net.lies   = says.down > 0.0f;
            net.liesAt = says.position;
            if (scene.registry().get<CharacterControllerComponent>(own).down > 0.0f && net.lies) return;  // its own body moves it
            setWalk(scene, own, want);
            if (g.m_options.predict) for (Step& s : steps) { step(g, s.command); s.after = walkOf(scene, own); }
            const Vec3 jump = (before - scene.transform(own).position).toFloat();
            if (jump.length() < 3.0f) slip += jump;
            else slip = {};
        }

        void step(NetGame& g, const Command& c)
        {
            platform::GivenActions actions{ &g.m_session.project.input, c.held, c.pressed, c.way };
            InputState in;
            in.given = &actions;
            in.map   = actions.map;
            turnBody(g.m_s.scene, own, c.yaw);
            g.m_s.physics.moveCharacter(g.m_s.scene, own, c.dt, &in, c.forward(), true);
        }

        void walk(NetGame& g, f32 dt, const InputState* in, const Vec3& ahead)
        {
            const platform::InputMap& map = g.m_session.project.input;
            Command c;
            c.dt    = (std::min)(dt, static_cast<f32>(kLongestFrame));
            c.yaw   = std::atan2(ahead.x, ahead.z);
            c.pitch = std::asin(std::clamp(ahead.y, -1.0f, 1.0f));
            const usize n = map.actions().size();
            c.held.resize(n); c.pressed.resize(n); c.way.resize(n);
            if (in)
                for (usize i = 0; i < n; ++i)
                {
                    const platform::InputAction& a = map.actions()[i];
                    c.held[i]    = in->actions().held(*in, a.name, false);
                    c.pressed[i] = in->actions().held(*in, a.name, true);
                    if (a.stick) c.way[i] = in->actions().value(*in, a.name);
                }
            // Exactly what the server will read.
            BitWriter w;
            writeCommand(w, map, c, nullptr);
            BitReader r(w.data());
            c = readCommand(r, map, nullptr);
            c.number = ++number;
            Scene& scene = g.m_s.scene;
            if (g.m_options.predict) step(g, c);
            steps.push_back({ c, walkOf(scene, own) });
            while (steps.size() > 400) steps.pop_front();
            unsent.push_back(std::move(c));
            while (unsent.size() > 200) unsent.pop_front();
        }

        void send(NetGame& g, f64 now_)
        {
            const bool commands = !unsent.empty() && now_ - lastSend >= 1.0 / 60.0 - 1e-3;
            if (commands)
            {
                lastSend = now_;
                const platform::InputMap& map = g.m_session.project.input;
                const usize count = (std::min)(unsent.size(), usize{ 100 });
                BitWriter w;
                w.bits(unsent[unsent.size() - count].number, 32);
                w.bits(count, 8);
                const Command* before = nullptr;
                for (usize i = unsent.size() - count; i < unsent.size(); ++i) { writeCommand(w, map, unsent[i], before); before = &unsent[i]; }
                u32 packet = 0;
                if (w.size() <= link.room() - 9) { g.sendData(server, token, link, w.data(), &packet); commandIn[packet] = unsent.back().number; }
                else while (unsent.size() > 20) unsent.pop_front();
            }
            for (u32 i = 0; i < 8 && link.wantsToSpeak(now_); ++i) g.sendData(server, token, link, {}, nullptr);
        }

        // ---- the others ----
        void placeAll(NetGame& g)
        {
            Scene& scene = g.m_s.scene;
            for (auto& [id, it] : items)
            {
                if (!it.bound) continue;
                for (usize i = 0; i < it.parts.size(); ++i)
                {
                    Part& p = it.parts[i];
                    if (p.track.settled || p.track.poses.empty() || !scene.isValid(p.e) || (id == ownItem && i == 0)) continue;
                    auto& q = p.track.poses;
                    while (q.size() > 1 && q[1].first <= show) q.pop_front();
                    Pose now_;
                    if (q.size() > 1 && show >= q[0].first)
                    {
                        const auto& [ta, a] = q[0];
                        const auto& [tb, b] = q[1];
                        const f32 t = static_cast<f32>((show - ta) / (std::max)(tb - ta, 1e-6));
                        const f32 far_ = (b.position - a.position).toFloat().length();
                        const bool jumped = far_ > 2.5f && far_ > (std::max)(a.velocity.length(), b.velocity.length()) * static_cast<f32>(tb - ta) * 3.0f;
                        now_ = jumped ? a : between(a, b, t);
                    }
                    else
                    {
                        now_ = q[0].second;
                        // Nothing newer: it goes on a little as it went. What stands still is not looked at again.
                        const f64 since = show - q[0].first;
                        if (since > 0.0 && p.track.moves && now_.velocity.lengthSq() > 0.01f && since < 0.25) now_.position += DVec3(now_.velocity * static_cast<f32>((std::min)(since, 0.1)));
                        else if (since > 0.3) p.track.settled = true;
                    }
                    const auto* cc = scene.registry().tryGet<CharacterControllerComponent>(p.e);
                    auto& net = scene.registry().get<NetworkComponent>(p.e);
                    net.lies   = cc && (now_.flags & Pose::Down);
                    net.liesAt = now_.position;
                    if (cc && cc->down > 0.0f && net.lies) continue;  // its own body moves it
                    place(scene, p.e, now_);
                    if (auto* sk = scene.registry().tryGet<SkinnedMeshComponent>(p.e); sk && cc)
                        sk->speedParam = std::clamp(std::sqrt(now_.velocity.x * now_.velocity.x + now_.velocity.z * now_.velocity.z) / (std::max)(cc->moveSpeed * cc->sprintMultiplier, 0.1f), 0.0f, 1.2f);
                }
            }
        }

        void happen(NetGame& g, const std::vector<u8>& bytes)
        {
            Scene& scene = g.m_s.scene;
            entity::EntityRuntime& rt = g.m_s.entities;
            BitReader r(bytes);
            (void)r.bits(32);
            const EventKind kind = static_cast<EventKind>(r.bits(2));
            ++g.m_stats.events;
            if (kind == EventKind::Native)
            {
                const u32 native = static_cast<u32>(r.number());
                const u64 about = r.bits(64);
                const u64 n = r.number();
                if (n > 16) return;
                std::vector<Value> args;
                for (u64 i = 0; i < n; ++i) args.push_back(readScript(r, scene));
                if (!r.ok()) return;
                (void)script::runNative(rt, scene, g.m_s.assets, native, scene.findByUuid(about), std::move(args));
            }
            else if (kind == EventKind::Spawn)
            {
                const u64 cls = r.bits(64), parent = r.bits(64);
                DVec3 at; at.x = r.real64(); at.y = r.real64(); at.z = r.real64();
                const Quat turn = r.turn();
                const Vec3 scale = r.vec();
                const EntityId above = parent ? scene.findByUuid(parent) : ecs::kNullEntity;
                if (!r.ok() || (parent && !scene.isValid(above))) return;
                if (const EntityId e = rt.spawn(cls, at, turn, above); scene.isValid(e)) scene.transform(e).scale = scale;
            }
            else
            {
                const std::string name = r.text(256);
                entity::Message m;
                m.from = scene.findByUuid(r.bits(64));
                m.to   = scene.findByUuid(r.bits(64));
                for (entity::MessageValue& v : m.values) v = readMessage(r, static_cast<usize>(r.bits(4)));
                if (!r.ok() || !scene.isValid(m.to)) return;
                m.type = rt.declareMessage(name);
                g.m_delivering = true;
                rt.send(std::move(m));
                g.m_delivering = false;
            }
        }

        void listen(NetGame& g, const std::vector<u8>& bytes)
        {
            BitReader r(bytes);
            const Say what = static_cast<Say>(r.bits(8));
            if (what == Say::Level)
            {
                epoch = static_cast<u8>(r.bits(8));
                level = r.text(1024);
                if (!r.ok()) return;
                clearLevel();
                if (!joined) { joined = true; g.m_s.entities.facts.restart(); }
                g.m_stage = Stage::Loading;
                levelWanted = true;
                opened = false;
            }
            else if (what == Say::Facts)
            {
                const u64 n = r.number();
                for (u64 i = 0; i < n && r.ok(); ++i)
                {
                    const std::string name = r.text(1024);
                    game::FactValue v = readFact(r);
                    if (r.ok()) g.m_s.entities.facts.set(name, std::move(v));
                }
            }
            else if (what == Say::Census)
            {
                if (static_cast<u8>(r.bits(8)) != epoch) return;
                const u64 n = r.number();
                if (n * 64 > r.left()) return;
                std::unordered_set<u64> there;
                for (u64 i = 0; i < n; ++i) there.insert(r.bits(64));
                Scene& scene = g.m_s.scene;
                std::vector<EntityId> extra;
                scene.registry().each<ClassInstanceComponent>([&](EntityId e, const ClassInstanceComponent& c) {
                    if (!c.cls.isValid() || !c.resolved || c.resolved->settings.network == NetworkMode::Own || there.contains(scene.uuid(e)) || scene.registry().has<NetworkComponent>(e)) return;
                    if (c.resolved->logic.empty() && !scene.registry().has<CharacterControllerComponent>(e) && !scene.registry().has<BreakableComponent>(e)) return;
                    for (EntityId p = scene.parentOf(e); scene.isValid(p); p = scene.parentOf(p)) if (classOf(scene, p)) return;  // a part of something
                    for (EntityId p = e; scene.isValid(p); p = scene.parentOf(p)) if (scene.registry().has<StreamedComponent>(p)) return;
                    extra.push_back(e);
                });
                const auto alone = [&](EntityId e) {
                    if (scene.registry().has<PieceComponent>(e) || classAbove(scene, e) || there.contains(scene.uuid(e))) return;
                    for (EntityId p = e; scene.isValid(p); p = scene.parentOf(p)) if (scene.registry().has<StreamedComponent>(p) || there.contains(scene.uuid(p))) return;
                    extra.push_back(e);
                };
                scene.registry().each<RigidBodyComponent>([&](EntityId e, const RigidBodyComponent& b) { if (b.bodyType == RigidBodyType::Dynamic) alone(e); });
                scene.registry().each<BreakableComponent>([&](EntityId e, const BreakableComponent&) { if (const auto* b = scene.registry().tryGet<RigidBodyComponent>(e); !b || b->bodyType != RigidBodyType::Dynamic) alone(e); });  // T25.9
                for (const EntityId e : extra) g.m_s.entities.destroy(e);
                g.m_stage = Stage::Playing;
            }
            else if (what == Say::Item) single(g, bytes, true);
            else if (what == Say::Away)
            {
                (void)r.bits(40);
                const f64 at = static_cast<f64>(r.bits(32)) * 0.001;
                aways.emplace_back(at, bytes);
            }
            else if (what == Say::Event)
            {
                if (static_cast<u8>(r.bits(8)) != epoch) return;
                BitReader t(std::span(bytes).subspan(2));
                const f64 at = static_cast<f64>(t.bits(32)) * 0.001;
                events.emplace_back(at, std::vector<u8>(bytes.begin() + 2, bytes.end()));
            }
            else if (what == Say::Players)
            {
                const u64 n = r.number();
                if (n > 255) return;
                std::vector<NetPlayer> all;
                for (u64 i = 0; i < n; ++i) { NetPlayer p; p.number = static_cast<i32>(r.bits(8)); p.name = r.text(256); p.pingMs = r.real(); all.push_back(std::move(p)); }
                if (r.ok()) players = std::move(all);
            }
        }

        void frame(NetGame& g, f32 dt, f32 real, const InputState* given, const Vec3& ahead)
        {
            Scene& scene = g.m_s.scene;
            ecs::Registry& reg = scene.registry();
            const f64 now_ = g.now();
            if (scene.isValid(own)) scene.transform(own).position -= DVec3(shownSlip);  // where it really is
            shownSlip = {};

            // The moment to show: as far behind as the server's rounds come unevenly, and never by leaps.
            const f64 late = g.m_options.showLateMs > 0.0f ? g.m_options.showLateMs * 0.001 : std::clamp(interval * 1.6 + spread * 3.0, interval, 0.35);
            const f64 target = now_ + offset - late;
            show += real;
            if (std::abs(target - show) > 0.4) show = target;
            else show += (target - show) * std::clamp(static_cast<f64>(real) * 3.0, 0.0, 1.0);
            g.m_stats.lateMs = static_cast<f32>((now_ + offset - show) * 1000.0) + link.stats().pingMs * 0.5f;  // with the way here
            scene.setTimeScale(timeScale);
            scene.setPlayTime((std::max)(0.0, playAt + (show - newest) * timeScale) - dt * timeScale);  // Scene::tick adds it again

            std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            while (!rounds.empty())
            {
                const auto next = std::min_element(rounds.begin(), rounds.end(), [](const Round& a, const Round& b) { return a.time < b.time; });
                if (next->time > show) break;
                const Round now2 = std::move(*next);
                rounds.erase(next);
                if (now2.one) single(g, now2.bytes, false);
                else round(g, now_, now2.bytes, false);
            }
            for (usize i = 0; i < aways.size();)
            {
                if (aways[i].first > show) { ++i; continue; }
                BitReader r(aways[i].second);
                (void)r.bits(8);
                const u8 of = static_cast<u8>(r.bits(8));
                const u32 tick = static_cast<u32>(r.bits(32));
                (void)r.bits(32);
                const u32 id = static_cast<u32>(r.number());
                const bool forGood = r.flag();
                if (r.ok() && of == epoch) { gone[id] = forGood ? 0xFFFFFFFFu : tick; drop(g, id, forGood); }
                aways.erase(aways.begin() + static_cast<std::ptrdiff_t>(i));
            }

            // Pieces of the level that have come in the meantime: the server says what is there once more.
            if (revision != scene.revision())
            {
                revision = scene.revision();
                for (auto& [id, it] : items)
                {
                    if (it.missing && scene.isValid(scene.findByUuid(it.uuid))) { it.missing = false; BitWriter w = message(Say::Want); w.number(id); link.say(w.data()); }
                    else if (it.bound && !scene.isValid(it.parts[0].e)) { it.bound = false; it.missing = true; }
                }
                if (!scene.isValid(own))
                {
                    own = {}; ownItem = 0;
                    reg.each<CharacterControllerComponent, NetworkComponent>([&](EntityId e, const CharacterControllerComponent& cc, NetworkComponent&) { if (cc.enablePlayerInput && cc.player == g.m_me && !scene.isValid(own)) own = e; });
                }
            }
            if (!scene.isValid(own))
                reg.each<CharacterControllerComponent, NetworkComponent>([&](EntityId e, const CharacterControllerComponent& cc, NetworkComponent&) { if (cc.enablePlayerInput && cc.player == g.m_me && !scene.isValid(own)) own = e; });
            if (scene.isValid(own) && !ownItem)
            {
                auto& n = reg.get<NetworkComponent>(own);
                n.role  = NetworkComponent::Role::Own;
                ownItem = n.item;
                steps.clear();
            }

            placeAll(g);
            if (scene.isValid(own))
            {
                if (dt > 0.0f) walk(g, dt, given, ahead);
                slip *= std::exp(-real * 9.0f);
                if (slip.lengthSq() < 1e-6f) slip = {};
                shownSlip = slip;
                scene.transform(own).position += DVec3(shownSlip);
            }
            else if (dt > 0.0f && !unsent.empty()) unsent.clear();

            // What happened up to this moment, when everything is where it was then.
            for (usize i = 0; i < events.size() && events[i].first <= show;)
            {
                const std::vector<u8> bytes = std::move(events[i].second);
                events.erase(events.begin() + static_cast<std::ptrdiff_t>(i));
                happen(g, bytes);
            }
        }
    };

    // =====================================================================================
    // Both
    // =====================================================================================
    NetGame::NetGame(const game::GameSystems& systems, game::GameSession& session) : m_s(systems), m_session(session) { session.network = this; }
    NetGame::~NetGame() { leave("the program ended"); m_session.network = nullptr; }

    void NetGame::addViewers(std::vector<entity::Viewer>& viewers) const
    {
        if (m_role != Role::Server) return;
        for (const auto& p : m_server->peers) if (m_s.scene.isValid(p->character)) viewers.push_back({ m_s.scene.transform(p->character).worldPosition, p->forward, -1.0f });
    }

    f64 NetGame::now() const
    {
        if (clock) return clock();
        static const auto start = std::chrono::steady_clock::now();
        return std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    }

    u64 NetGame::gameHash() const
    {
        u64 h = mix(typesHash(), script::nativesHash());
        h = mix(h, hashOf(m_session.project.name));
        for (const platform::InputAction& a : m_session.project.input.actions()) h = mix(h, hashOf(a.name) + a.stick);
        return mix(h, m_session.project.version);
    }

    void NetGame::say(const std::string& what)
    {
        ACH_LOG_INFO("Net", "{}", what);
        if (tell) tell(what);
    }

    void NetGame::sendData(const Address& to, u32 token, Link& link, std::span<const u8> body, u32* number)
    {
        BitWriter w = head(Kind::Data);
        w.bits(token, 32);
        w.bytes(link.pack(now(), body, number));
        m_out.send(*m_wire, now(), to, w.data());
    }

    bool NetGame::host(const NetOptions& options, std::string& error)
    {
        std::unique_ptr<Wire> wire = openWire(options.port, options.onlyThisComputer, error);
        if (!wire) return false;
        hostOn(std::move(wire), options);
        return true;
    }

    void NetGame::hostOn(std::unique_ptr<Wire> wire, const NetOptions& options)
    {
        leave();
        m_error.clear();
        m_options = options;
        m_options.mostPlayers = std::clamp(m_options.mostPlayers, 1u, static_cast<u32>(platform::kMostPlayers));
        m_options.sendRate    = std::clamp(m_options.sendRate, 5.0f, 120.0f);
        if (m_options.name.empty()) m_options.name = "Player 1";
        m_wire = std::move(wire);
        m_out = {};
        m_out.weather = options.weather;
        m_role = Role::Server;
        m_stage = Stage::Playing;
        m_me = 0;
        m_stats = {};
        m_server = std::make_unique<Server>();
        m_server->started = now();
        m_server->secret  = Scene::newUuid();
        m_s.scene.setLocalPlayer(0);
        m_s.entities.net = this;
        say(std::format("Others can join at {}", address()));
    }

    bool NetGame::join(const std::string& where, const NetOptions& options, std::string& error)
    {
        const Address to = Address::parse(where, options.port);
        if (!to.isValid()) { error = std::format("'{}' is no computer that can be found", where); return false; }
        std::unique_ptr<Wire> wire = openWire(0, (to.ip >> 24) == 127, error);
        if (!wire) return false;
        joinOn(std::move(wire), to, options);
        return true;
    }

    void NetGame::joinOn(std::unique_ptr<Wire> wire, const Address& server, const NetOptions& options)
    {
        leave();
        m_error.clear();
        m_options = options;
        m_wire = std::move(wire);
        m_out = {};
        m_out.weather = options.weather;
        m_role  = Role::Client;
        m_stage = Stage::Asking;
        m_stats = {};
        m_client = std::make_unique<Client>();
        m_client->server = server;
        m_client->salt   = Scene::newUuid();
        m_client->asking = now();
    }

    void NetGame::leave(const std::string& why)
    {
        if (m_role == Role::Alone) return;
        Scene& scene = m_s.scene;
        if (m_role == Role::Server)
            while (!m_server->peers.empty()) m_server->drop(*this, 0, why);
        else if (m_client->token)
        {
            BitWriter w = head(Kind::Bye);
            w.bits(m_client->token, 32);
            w.text(why);
            for (u32 i = 0; i < 3; ++i) m_wire->send(m_client->server, w.data());
        }
        const bool again = m_role == Role::Client && m_stage != Stage::Asking && m_session.running();
        m_role  = Role::Alone;
        m_stage = Stage::Off;
        m_me    = 0;
        m_session.guest = false;
        m_server.reset();
        m_client.reset();
        m_wire.reset();
        m_s.entities.net = nullptr;
        scene.setLocalPlayer(-1);
        std::vector<EntityId> marked;
        scene.registry().each<NetworkComponent>([&](EntityId e, const NetworkComponent&) { marked.push_back(e); });
        for (const EntityId e : marked) scene.registry().remove<NetworkComponent>(e);
        if (again) m_session.requestRestart();  // this level, alone
    }

    std::vector<NetPlayer> NetGame::players() const
    {
        if (m_role == Role::Client) return m_client->players;
        std::vector<NetPlayer> all{ { 0, m_options.name.empty() ? "Player 1" : m_options.name, 0.0f } };
        if (m_server) for (const auto& p : m_server->peers) all.push_back({ p->number, p->name, p->link.stats().pingMs });
        return all;
    }

    std::string NetGame::address() const
    {
        if (!m_wire) return {};
        Address a = m_wire->local();
        if (a.ip == 0) if (const std::vector<Address> own = ownAddresses(); !own.empty()) a.ip = own[0].ip;
        return a.text();
    }

    void NetGame::levelOpened(bool fresh)
    {
        if (m_role == Role::Server)
        {
            Server& s = *m_server;
            s.items.clear();
            s.itemOf.clear();
            s.touched.clear();
            s.spawned.clear();
            s.spawnedHere.clear();
            s.revision = 0;
            ++s.epoch;
            s.pristine = fresh;  // and nothing has run in it yet
            s.findItems(*this);
            s.pristine = false;
            for (const auto& p : s.peers) s.openLevel(*this, *p);
        }
        else if (m_role == Role::Client && m_stage == Stage::Loading)
        {
            Client& c = *m_client;
            c.clearLevel();
            c.opened = true;
            BitWriter w = message(Say::Ready);
            w.bits(c.epoch, 8);
            c.link.say(w.data());
        }
    }

    // ---- what comes in ---------------------------------------------------------------------------------------------------
    void NetGame::receive(f64 now_)
    {
        m_out.flush(*m_wire, now_);
        Address from;
        std::vector<u8> packet, body, words;
        for (u32 n = 0; n < 4096 && m_wire && m_wire->receive(from, packet); ++n)
        {
            BitReader r(packet);
            if (r.bits(32) != kMagic) continue;
            const Kind kind = static_cast<Kind>(r.bits(8));
            if (m_role == Role::Server)
            {
                Server& s = *m_server;
                if (kind == Kind::Data)
                {
                    const u32 token = static_cast<u32>(r.bits(32));
                    Server::Peer* p = r.ok() ? s.find(from, token) : nullptr;
                    if (!p || !p->link.unpack(now_, std::span(packet).subspan(9), body)) continue;
                    BitReader b(body);
                    s.hear(*this, *p, b);
                    while (p->link.hear(words)) s.listen(*this, *p, words);
                }
                else if (kind == Kind::Bye)
                {
                    const u32 token = static_cast<u32>(r.bits(32));
                    const std::string why = r.text(256);
                    for (usize i = 0; i < s.peers.size(); ++i) if (r.ok() && s.peers[i]->address == from && s.peers[i]->token == token) { s.drop(*this, i, why); break; }
                }
                else if (kind == Kind::Search)
                {
                    const u32 stamp = static_cast<u32>(r.bits(32));
                    if (!r.ok()) continue;
                    BitWriter w = head(Kind::Here);
                    w.bits(stamp, 32);
                    w.text(m_session.project.name); w.text(m_session.level()); w.text(m_options.name);
                    w.number(s.peers.size() + 1); w.number(m_options.mostPlayers);
                    m_out.send(*m_wire, now_, from, w.data());
                }
                else if (kind == Kind::Hello)
                {
                    // Nothing is kept for somebody who only says hello: the cookie proves that the address is theirs.
                    const u64 salt = r.bits(64);
                    if (!r.ok() || packet.size() < 64) continue;
                    BitWriter w = head(Kind::Cookie);
                    w.bits(salt, 64);
                    w.bits(mix(mix(mix(s.secret, from.ip), from.port), salt), 64);
                    m_out.send(*m_wire, now_, from, w.data());
                }
                else if (kind == Kind::Join)
                {
                    const u64 salt = r.bits(64), cookie = r.bits(64), hash = r.bits(64);
                    std::string name = r.text(64);
                    if (!r.ok() || cookie != mix(mix(mix(s.secret, from.ip), from.port), salt)) continue;
                    std::string no;
                    Server::Peer* p = s.find(from, 0);
                    if (p && p->salt != salt) { for (usize i = 0; i < s.peers.size(); ++i) if (s.peers[i].get() == p) { s.drop(*this, i, "came again"); break; } p = nullptr; }
                    if (!p)
                    {
                        if (hash != gameHash()) no = "this is another game or another version of it";
                        else if (s.peers.size() + 1 >= m_options.mostPlayers) no = "the game is full";
                        else
                        {
                            auto made = std::make_unique<Server::Peer>();
                            p = made.get();
                            p->address = from;
                            p->salt    = salt;
                            do p->token = static_cast<u32>(Scene::newUuid()); while (p->token == 0);
                            for (p->number = 1; std::any_of(s.peers.begin(), s.peers.end(), [&](const auto& q) { return q->number == p->number; }); ++p->number) {}
                            p->name = name.empty() ? std::format("Player {}", p->number + 1) : std::move(name);
                            p->link.start(now_);
                            p->link.settled = [p](u32 number, bool arrived) {
                                const auto at = p->sent.find(number);
                                if (at == p->sent.end()) return;
                                if (!arrived)
                                {
                                    for (const auto& [id, before] : at->second.items) if (const auto k = p->known.find(id); k != p->known.end()) k->second.sent = (std::min)(k->second.sent, before);
                                    for (Server::Event& e : at->second.events) p->events.push_back(std::move(e));
                                }
                                p->sent.erase(at);
                            };
                            s.peers.push_back(std::move(made));
                            s.openLevel(*this, *p);
                            s.playersTold = 0.0;
                            say(std::format("{} has joined from {}", p->name, from.text()));
                        }
                    }
                    BitWriter w = head(no.empty() ? Kind::Welcome : Kind::No);
                    w.bits(salt, 64);
                    if (no.empty()) { w.bits(p->token, 32); w.bits(static_cast<u32>(p->number), 8); w.real(m_options.sendRate); }
                    else w.text(no);
                    m_out.send(*m_wire, now_, from, w.data());
                }
            }
            else if (m_role == Role::Client)
            {
                Client& c = *m_client;
                if (from != c.server) continue;
                if (kind == Kind::Data)
                {
                    if (!c.token || static_cast<u32>(r.bits(32)) != c.token || !c.link.unpack(now_, std::span(packet).subspan(9), body)) continue;
                    while (c.link.hear(words)) c.listen(*this, words);
                    if (!body.empty() && c.opened) c.round(*this, now_, body, true);
                }
                else if (kind == Kind::Cookie && m_stage == Stage::Asking)
                {
                    if (r.bits(64) != c.salt) continue;
                    c.cookie  = r.bits(64);
                    c.lastAsk = -10.0;
                }
                else if (kind == Kind::Welcome && !c.token)
                {
                    if (r.bits(64) != c.salt) continue;
                    c.token = static_cast<u32>(r.bits(32));
                    m_me = static_cast<i32>(r.bits(8));
                    c.interval = 1.0 / std::clamp(r.real(), 5.0f, 120.0f);
                    c.link.start(now_);
                    c.link.settled = [&c](u32 number, bool arrived) {
                        const auto at = c.commandIn.find(number);
                        if (at == c.commandIn.end()) return;
                        if (arrived) while (!c.unsent.empty() && c.unsent.front().number <= at->second) c.unsent.pop_front();
                        c.commandIn.erase(at);
                    };
                    m_stage = Stage::Loading;
                    m_s.scene.setLocalPlayer(m_me);
                    m_s.entities.net = this;
                    m_session.guest = true;
                    say(std::format("Joined as player {}", m_me + 1));
                }
                else if (kind == Kind::No || kind == Kind::Bye)
                {
                    if (kind == Kind::No ? r.bits(64) != c.salt : static_cast<u32>(r.bits(32)) != c.token || !c.token) continue;
                    m_error = r.text(256);
                    say("The server says: " + m_error);
                    const std::string why = m_error;
                    leave(why);
                    m_error = why;
                    return;
                }
            }
        }
    }

    const InputState* NetGame::begin(f32 dt, f32 real, const InputState* given, const Vec3& ahead)
    {
        if (m_ask != Ask::Nothing)
        {
            const Ask what = std::exchange(m_ask, Ask::Nothing);
            std::string error;
            if (what == Ask::Leave) leave();
            else if (!(what == Ask::Host ? host(defaults, error) : join(m_askAddress, defaults, error))) { m_error = error; say("No game on several computers: " + error); }
        }
        const f64 now_ = now();
        searching(now_);
        if (m_role == Role::Alone) return given;
        const auto began = std::chrono::steady_clock::now();
        receive(now_);
        if (m_role == Role::Alone) return nullptr;

        if (m_role == Role::Client)
        {
            Client& c = *m_client;
            if (m_stage == Stage::Asking)
            {
                if (now_ - c.asking > 8.0) { leave(); m_error = "nobody answers there"; say("Not joined: " + m_error); return nullptr; }
                if (now_ - c.lastAsk > 0.25)
                {
                    c.lastAsk = now_;
                    BitWriter w = head(c.cookie ? Kind::Join : Kind::Hello);
                    w.bits(c.salt, 64);
                    if (c.cookie) { w.bits(c.cookie, 64); w.bits(gameHash(), 64); w.text(m_options.name); }
                    while (w.size() < 64) w.bits(0, 8);  // the answer is never longer than the question
                    m_out.send(*m_wire, now_, c.server, w.data());
                }
            }
            else if (now_ - c.link.lastHeard() > (m_stage == Stage::Playing ? kSilence : kSilenceLoading))
            {
                leave("nothing was heard");
                m_error = "the connection was lost";
                say(m_error);
                return nullptr;
            }
            if (c.levelWanted) { c.levelWanted = false; m_session.requestFresh(c.level); }
            if (m_stage == Stage::Playing) c.frame(*this, dt, real, given, ahead);
            m_stats.link    = c.link.stats();
            m_stats.players = static_cast<u32>(c.players.size());
            m_stats.shared  = static_cast<u32>(c.items.size());
        }
        else
        {
            Server& s = *m_server;
            for (usize i = 0; i < s.peers.size();)
            {
                if (now_ - s.peers[i]->link.lastHeard() > (s.peers[i]->ready ? kSilence : kSilenceLoading)) s.drop(*this, i, "nothing was heard");
                else ++i;
            }
            for (const auto& p : s.peers) if (p->ready) s.walk(*this, *p, dt);
            m_stats.players = static_cast<u32>(s.peers.size()) + 1;
            LinkStats all;
            for (const auto& p : s.peers)
            {
                const LinkStats l = p->link.stats();
                all.pingMs = (std::max)(all.pingMs, l.pingMs); all.lossPercent = (std::max)(all.lossPercent, l.lossPercent); all.jitterMs = (std::max)(all.jitterMs, l.jitterMs);
                all.sentKBs += l.sentKBs; all.receivedKBs += l.receivedKBs; all.packetsSent += l.packetsSent; all.packetsReceived += l.packetsReceived; all.packetsLost += l.packetsLost;
                all.bytesSent += l.bytesSent; all.bytesReceived += l.bytesReceived; all.waiting += l.waiting;
            }
            m_stats.link = all;
        }

        // Who does what: the player here and, at the server, the others.
        const InputState* mine = given && given->players ? given->players->of[static_cast<usize>(m_me)] : given;
        m_inputs = {};
        m_inputs.of[static_cast<usize>(m_me)]      = mine ? mine : given;
        m_inputs.forward[static_cast<usize>(m_me)] = ahead;
        if (given) m_all = *given;
        else { m_all = {}; m_all.map = &m_session.controls; }
        if (m_server && !m_server->peers.empty())
        {
            // What belongs to nobody, a door for example, hears all of them.
            Server& s = *m_server;
            const platform::InputMap& map = m_session.project.input;
            const usize n = map.actions().size();
            s.everybody.map = &map;
            s.everybody.held.assign(n, 0); s.everybody.pressed.assign(n, 0); s.everybody.way.assign(n, {});
            if (given)
                for (usize i = 0; i < n; ++i)
                {
                    const platform::InputAction& a = map.actions()[i];
                    s.everybody.held[i]    = given->actions().held(*given, a.name, false);
                    s.everybody.pressed[i] = given->actions().held(*given, a.name, true);
                    if (a.stick) s.everybody.way[i] = given->actions().value(*given, a.name);
                }
            for (const auto& p : s.peers)
            {
                if (!p->ready || !p->input.given) continue;
                m_inputs.of[static_cast<usize>(p->number)]      = &p->input;
                m_inputs.forward[static_cast<usize>(p->number)] = p->forward;
                for (usize i = 0; i < n; ++i)
                {
                    s.everybody.held[i]    |= i < p->actions.held.size() ? p->actions.held[i] : u8{ 0 };
                    s.everybody.pressed[i] |= i < p->actions.pressed.size() ? p->actions.pressed[i] : u8{ 0 };
                }
            }
            m_all.given = &s.everybody;
        }
        m_all.players = &m_inputs;
        m_stats.milliseconds = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - began).count();
        return given || (m_server && !m_server->peers.empty()) ? &m_all : nullptr;
    }

    void NetGame::end()
    {
        if (m_role == Role::Alone) return;
        const auto began = std::chrono::steady_clock::now();
        const f64 now_ = now();
        if (m_role == Role::Server)
        {
            Server& s = *m_server;
            if (now_ >= s.nextRound)
            {
                const f64 every = 1.0 / m_options.sendRate;
                s.nextRound = now_ - s.nextRound > every ? now_ + every : s.nextRound + every;
                if (s.peers.empty()) ++s.tick;
                else s.round(*this, now_);
            }
            for (const auto& p : s.peers) for (u32 i = 0; i < 4 && p->link.wantsToSpeak(now_); ++i) sendData(p->address, p->token, p->link, {}, nullptr);
        }
        else if (m_client->token) m_client->send(*this, now_);
        m_out.flush(*m_wire, now_);
        m_stats.milliseconds += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - began).count();
        if (m_stats.players > 1) { m_msSum += m_stats.milliseconds; m_msMost = (std::max)(m_msMost, m_stats.milliseconds); ++m_frames; }
        writeLog();
    }

    bool netArgument(std::string_view arg, const std::function<std::string()>& next, NetStart& out)
    {
        const auto number = [&] { return static_cast<f32>(std::atof(next().c_str())); };
        if (arg == "--host") out.host = true;
        else if (arg == "--join") out.join = next();
        else if (arg == "--net-port") out.options.port = static_cast<u16>(std::clamp(number(), 1.0f, 65535.0f));
        else if (arg == "--net-name") out.options.name = next();
        else if (arg == "--net-players") out.options.mostPlayers = static_cast<u32>(std::clamp(number(), 1.0f, static_cast<f32>(platform::kMostPlayers)));
        else if (arg == "--net-rate") out.options.sendRate = number();
        else if (arg == "--net-local") out.options.onlyThisComputer = true;
        else if (arg == "--net-delay") out.options.weather.delayMs = number();
        else if (arg == "--net-jitter") out.options.weather.jitterMs = number();
        else if (arg == "--net-loss") out.options.weather.lossPercent = number();
        else if (arg == "--no-net-prediction") out.options.predict = false;
        else if (arg == "--net-log") out.log = next();
        else return false;
        return true;
    }

    void NetGame::report() const
    {
        if (m_role == Role::Alone) { if (!m_error.empty()) ACH_LOG_INFO("Net", "Alone at the end: {}", m_error); return; }
        const LinkStats& l = m_stats.link;
        ACH_LOG_INFO("Net", "{}: {} players, {} shared entities | ping {:.0f} ms, jitter {:.1f} ms, loss {:.1f} % | {} packets, {:.1f} KiB sent, {} packets, {:.1f} KiB received | {} events, {} messages",
            m_role == Role::Server ? "Server" : "Client", m_stats.players, m_stats.shared, l.pingMs, l.jitterMs, l.lossPercent, l.packetsSent, l.bytesSent / 1024.0, l.packetsReceived, l.bytesReceived / 1024.0, m_stats.events, m_stats.messages);
        if (m_role == Role::Client) ACH_LOG_INFO("Net", "Others shown {:.0f} ms late | own character put right {} times, {:.3f} m on average, {:.3f} m at most", m_stats.lateMs, m_stats.corrected, m_stats.correctedBy, m_stats.worstCorrection);
        else ACH_LOG_INFO("Net", "{} frames without news from a player", m_stats.commandsLate);
        if (m_frames) ACH_LOG_INFO("Net", "CPU {:.3f} ms on average, {:.3f} ms at most over {} frames", m_msSum / static_cast<f64>(m_frames), m_msMost, m_frames);
    }

    void NetGame::writeLog()
    {
        if (logFile.empty() || m_stage != Stage::Playing) return;
        Scene& scene = m_s.scene;
        const i64 second = static_cast<i64>(std::floor(scene.playTime()));
        if (second == m_logged) return;
        m_logged = second;
        if (!m_log.is_open()) m_log.open(logFile);
        std::vector<std::pair<u64, std::string>> lines;
        const auto line = [&](u64 uuid) {
            const EntityId e = scene.findByUuid(uuid);
            if (!scene.isValid(e)) return;
            const TransformComponent& t = scene.registry().get<TransformComponent>(e);
            std::string s = std::format("{} {:016x} {:.2f} {:.2f} {:.2f} {:.3f}", second, uuid, t.worldPosition.x, t.worldPosition.y, t.worldPosition.z, t.rotation.y);
            if (const auto* a = scene.registry().tryGet<AttributesComponent>(e)) for (const auto& x : a->run.attributes) s += std::format(" {:.1f}", x.value);
            const auto* cc = scene.registry().tryGet<CharacterControllerComponent>(e);
            lines.emplace_back(uuid, s + std::format(" | {} {}\n", scene.name(e), cc && cc->enablePlayerInput ? cc->player : -1)); };
        if (m_server) for (const auto& [id, it] : m_server->items) line(it.uuid);
        else if (m_client) for (const auto& [id, it] : m_client->items) if (it.bound) line(it.uuid);
        std::sort(lines.begin(), lines.end());
        for (const auto& [uuid, s] : lines) m_log << s;
        m_log.flush();
    }

    // ---- games in this network -------------------------------------------------------------------------------------------
    void NetGame::search(u16 port)
    {
        m_found.clear();
        std::string error;
        m_searchWire = openWire(0, false, error);
        if (!m_searchWire) { ACH_LOG_WARN("Net", "No search for games: {}", error); return; }
        m_searchFrom = now();
        BitWriter w = head(Kind::Search);
        w.bits(static_cast<u32>(m_searchFrom * 1000.0), 32);
        m_searchWire->send({ 0xFFFFFFFFu, port }, w.data());
        m_searchWire->send({ 0x7F000001u, port }, w.data());
    }

    void NetGame::searching(f64 now_)
    {
        if (!m_searchWire) return;
        Address from;
        std::vector<u8> packet;
        while (m_searchWire->receive(from, packet))
        {
            BitReader r(packet);
            if (r.bits(32) != kMagic || static_cast<Kind>(r.bits(8)) != Kind::Here) continue;
            FoundGame f;
            const u32 stamp = static_cast<u32>(r.bits(32));
            f.address = from;
            f.game = r.text(256); f.level = r.text(1024); f.name = r.text(256);
            f.players = static_cast<u32>(r.number()); f.most = static_cast<u32>(r.number());
            f.pingMs = static_cast<f32>(now_ * 1000.0 - stamp);
            // This computer answers twice, under both of its addresses.
            if (r.ok() && std::none_of(m_found.begin(), m_found.end(), [&](const FoundGame& o) { return o.address.port == f.address.port && o.name == f.name && o.level == f.level; })) m_found.push_back(std::move(f));
        }
        if (now_ - m_searchFrom > 2.0) m_searchWire.reset();
    }

    // ---- what the entities ask -------------------------------------------------------------------------------------------
    bool NetGame::runsHere(EntityId e) const
    {
        if (m_role != Role::Client) return true;
        const EntityClass* c = classOf(m_s.scene, e);
        return !c || c->settings.network != NetworkMode::Shared;
    }

    bool NetGame::passOn(const entity::Message& m)
    {
        if (m_delivering || !m_s.scene.isValid(m.to)) return false;
        const EntityClass* c = classAbove(m_s.scene, m.to);
        if (!c || c->settings.network == NetworkMode::Own) return false;
        const std::string& name = m_s.entities.messageName(m.type);
        const bool may = listed(c->settings.networkMessages, name);
        if (m_role == Role::Client)
        {
            if (!may) return c->settings.network == NetworkMode::Shared;
            BitWriter w = message(Say::Tell);
            w.text(name);
            w.bits(m_s.scene.uuid(m.to), 64);
            for (const entity::MessageValue& v : m.values) writeMessage(w, v);
            m_client->link.say(w.data());
            ++m_stats.messages;
            return true;
        }
        if (may && m_role == Role::Server && c->settings.network == NetworkMode::SharedLogic)
        {
            BitWriter w;
            w.bits(static_cast<u32>(EventKind::Message), 2);
            w.text(name);
            w.bits(m_s.scene.isValid(m.from) ? m_s.scene.uuid(m.from) : 0, 64);
            w.bits(m_s.scene.uuid(m.to), 64);
            for (const entity::MessageValue& v : m.values) writeMessage(w, v);
            m_server->event(*this, w, true, -1, 0);
        }
        return false;
    }

    bool NetGame::called(u32 native, EntityId speaker, EntityId about, std::span<const Value> args)
    {
        m_speakers.push_back(speaker);
        const NetKind kind = script::netKind(native);
        if (kind == NetKind::None) return m_role != Role::Client || !script::onlyServer(native);
        if (m_role != Role::Server) return true;
        if (kind == NetKind::Changes)
        {
            changed(about);
            if (!args.empty() && args[0].kind() == ValueKind::Entity) changed(args[0].toEntity());
            return true;
        }
        const EntityClass* c = classAbove(m_s.scene, speaker);
        if (c && c->settings.network != NetworkMode::Shared) return true;  // the others do it themselves
        const i32 player = kind == NetKind::Screen ? playerAbove(m_s.scene, speaker) : -1;
        if (player == 0 || m_server->peers.empty()) return player <= 0;
        BitWriter w;
        w.bits(static_cast<u32>(EventKind::Native), 2);
        w.number(native);
        w.bits(m_s.scene.isValid(about) ? m_s.scene.uuid(about) : 0, 64);
        w.number(args.size());
        for (const Value& v : args) writeScript(w, m_s.scene, v);
        u32 item = 0;
        for (EntityId e = speaker; m_s.scene.isValid(e) && !item; e = m_s.scene.parentOf(e)) if (const auto i = m_server->itemOf.find(e.pack()); i != m_server->itemOf.end()) item = i->second;
        m_server->event(*this, w, kind != NetKind::Seen, player, item);
        return player < 0;
    }

    void NetGame::returned() { if (!m_speakers.empty()) m_speakers.pop_back(); }

    void NetGame::changed(EntityId e)
    {
        if (m_role != Role::Server || !m_s.scene.isValid(e)) return;
        if (const auto i = m_server->itemOf.find(e.pack()); i != m_server->itemOf.end()) { if (const auto it = m_server->items.find(i->second); it != m_server->items.end()) it->second.force = true; return; }
        if (const EntityClass* c = classAbove(m_s.scene, e); c && c->settings.network == NetworkMode::Own) return;
        auto& t = m_server->touched;
        if (std::find(t.begin(), t.end(), e) == t.end()) t.push_back(e);
    }

    void NetGame::spawned(EntityId e, u64 classId)
    {
        if (m_role != Role::Server) return;
        const EntityClass* c = classOf(m_s.scene, e);
        if (!c || !classId) return;
        if (c->settings.network != NetworkMode::Own) { m_server->spawnedHere.insert(m_s.scene.uuid(e)); return; }
        const EntityClass* by = m_speakers.empty() ? nullptr : classAbove(m_s.scene, m_speakers.back());
        if (by && by->settings.network != NetworkMode::Shared) return;
        const TransformComponent& t = m_s.scene.transform(e);
        const EntityId parent = m_s.scene.parentOf(e);
        BitWriter w;
        w.bits(static_cast<u32>(EventKind::Spawn), 2);
        w.bits(classId, 64);
        w.bits(m_s.scene.isValid(parent) ? m_s.scene.uuid(parent) : 0, 64);
        w.real64(t.position.x); w.real64(t.position.y); w.real64(t.position.z);
        w.turn(t.rotation);
        w.vec(t.scale);
        m_server->event(*this, w, false, -1, 0);
    }

    bool NetGame::maySpawn(u64 classId) const
    {
        if (m_role != Role::Client) return true;
        const std::shared_ptr<const EntityClass> c = m_s.assets.classLibrary().find(classId);
        return !c || c->settings.network == NetworkMode::Own;
    }

    void NetGame::destroyed(EntityId e)
    {
        if (m_role != Role::Server) return;
        if (const auto i = m_server->itemOf.find(e.pack()); i != m_server->itemOf.end())
            if (const auto it = m_server->items.find(i->second); it != m_server->items.end() && it->second.parts[0].e == e) it->second.destroyed = true;
    }
}
