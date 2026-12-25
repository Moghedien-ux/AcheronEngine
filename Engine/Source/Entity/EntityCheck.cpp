// T21.1: self-test of the entity classes and the runtime, and the scene of --entity-bench.
#include <Acheron/Entity/EntityCheck.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <algorithm>
#include <cmath>

namespace acheron::entity
{
    using world::LightComponent;
    using world::RotatorComponent;
    using world::Scene;
    using reflect::EntityRef;

    namespace
    {
        const char* const kBase = R"({ "format": "AcheronClass", "version": 1, "name": "Base", "settings": { "logic": "SelfTestLogic", "updateNear": 10, "updateSleep": 100 },
            "properties": [ { "name": "openAngle", "type": "Float", "default": 90, "min": 0, "max": 180 },
                            { "name": "tags", "type": "String", "array": true, "default": [ "wood", "old" ] },
                            { "name": "handle", "type": "Entity", "default": "node:Panel/Handle" } ],
            "components": { "Rotator": { "degreesPerSecond": 10 } },
            "children": [ { "id": "Panel", "components": { "Transform": { "position": [ 0, 1, 0 ] } },
                            "children": [ { "id": "Handle", "components": { "Light": { "intensity": 5, "range": 3 } } } ] } ] })";
        const char* const kMid = R"({ "format": "AcheronClass", "version": 1, "name": "Mid", "parent": "selftest://Base",
            "values": { "openAngle": 120 }, "children": [ { "id": "Panel", "components": { "Transform": { "scale": [ 1, 2, 1 ] } } } ] })";
        const char* const kLeaf = R"({ "format": "AcheronClass", "version": 1, "name": "Leaf", "parent": "selftest://Mid",
            "properties": [ { "name": "locked", "type": "Bool", "default": true } ], "removed": [ "Rotator" ],
            "children": [ { "id": "Panel", "children": [ { "id": "Handle", "components": { "Light": { "intensity": 9 } } } ] },
                          { "id": "Lamp", "class": "selftest://Lamp", "values": { "power": 3 } } ] })";
        const char* const kLamp = R"({ "format": "AcheronClass", "version": 1, "name": "Lamp",
            "properties": [ { "name": "power", "type": "Int", "default": 1 }, { "name": "bulb", "type": "Entity", "default": "node:Bulb" } ],
            "children": [ { "id": "Bulb", "components": { "Light": { "intensity": 2 } } } ] })";

        u64 addText(content::AssetDatabase& assets, const std::string& path, const std::string& json)
        {
            content::ClassAsset c{};
            c.name = path.substr(path.rfind('/') + 1);
            c.json = json;
            return assets.addClass(path, std::move(c));
        }

        EntityId childOf(const Scene& scene, EntityId e, std::string_view node)
        {
            for (const EntityId c : scene.childrenOf(e))
            {
                const auto* i = scene.registry().tryGet<ClassInstanceComponent>(c);
                if (i && i->node == node) return c;
            }
            return ecs::kNullEntity;
        }

        struct Record { std::vector<std::string> events; u32 updates{ 0 }; f64 seconds{ 0.0 }; };
        Record g_record;

        class SelfTestLogic final : public EntityLogic
        {
            void start(EntityContext& ctx) override { g_record.events.push_back("start " + ctx.scene.name(ctx.self)); }
            void update(EntityContext&, f32 dt) override { ++g_record.updates; g_record.seconds += dt; }
            void message(EntityContext& ctx, const Message& m) override
            {
                g_record.events.push_back(ctx.runtime.messageName(m.type));
                if (ctx.runtime.messageName(m.type) == "ping") ctx.runtime.send(ctx.self, m.from, ctx.runtime.declareMessage("pong"), { m.get<i32>(0) + 1 });
                if (ctx.runtime.messageName(m.type) == "vanish") ctx.runtime.destroy(ctx.self);
            }
            void stop(EntityContext& ctx) override { g_record.events.push_back("stop " + ctx.scene.name(ctx.self)); }
        };

        // --entity-bench: turns its entity, as a prop with a little logic would.
        class BenchLogic final : public EntityLogic
        {
            void update(EntityContext& ctx, f32 dt) override
            {
                const f32* speed = ctx.property<f32>("speed");
                m_angle = std::fmod(m_angle + (speed ? *speed : 1.0f) * dt, 6.2831853f);
                ctx.transform().rotation = Quat::fromAxisAngle({ 0.0f, 1.0f, 0.0f }, m_angle);
            }
            f32 m_angle{ 0.0f };
        };
    }

    void checkEntityClasses(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& check)
    {
        LogicRegistry::instance().add("SelfTestLogic", [] { return std::make_unique<SelfTestLogic>(); });
        ClassLibrary& lib = assets.classLibrary();
        const u64 leafId = addText(assets, "selftest://Leaf", kLeaf);  // before its parents: found when needed
        const u64 midId  = addText(assets, "selftest://Mid", kMid);
        (void)addText(assets, "selftest://Lamp", kLamp);
        const u64 baseId = addText(assets, "selftest://Base", kBase);

        // ---- inheritance ----
        const auto leaf = lib.find(leafId);
        check(leaf && leaf->isA(midId) && leaf->isA(baseId) && leaf->properties->fields.size() == 4, "T21.1: a class of three levels resolves");
        if (!leaf) return;
        Scene scene;
        const EntityId a = lib.spawn(scene, leafId, { 1.0, 0.0, 0.0 });
        const EntityId b = lib.spawn(scene, leafId, { 2.0, 0.0, 0.0 });
        ecs::Registry& reg = scene.registry();
        const auto value = [&](Scene& s, EntityId e) -> ClassInstanceComponent& { return s.registry().get<ClassInstanceComponent>(e); };
        const auto handleOf = [&](Scene& s, EntityId e) { return childOf(s, childOf(s, e, "Panel"), "Handle"); };
        {
            const EntityId panel = childOf(scene, a, "Panel"), handle = handleOf(scene, a), lamp = childOf(scene, a, "Lamp");
            const bool parts = scene.isValid(panel) && scene.isValid(handle) && scene.isValid(lamp) && !reg.has<RotatorComponent>(a);
            check(parts && *value(scene, a).values.find<f32>("openAngle") == 120.0f && *value(scene, a).values.find<bool>("locked") &&
                  value(scene, a).values.find<std::vector<std::string>>("tags")->size() == 2 && scene.transform(panel).position.y == 1.0 &&
                  scene.transform(panel).scale.y == 2.0f && reg.get<LightComponent>(handle).intensity == 9.0f && reg.get<LightComponent>(handle).range == 3.0f,
                  "T21.1: values come from the nearest level that sets them");
            check(parts && scene.find(*value(scene, a).values.find<EntityRef>("handle")) == handle && scene.find(*value(scene, b).values.find<EntityRef>("handle")) == handleOf(scene, b) &&
                  *value(scene, lamp).values.find<i32>("power") == 3 && scene.find(*value(scene, lamp).values.find<EntityRef>("bulb")) == childOf(scene, lamp, "Bulb"),
                  "T21.1: references inside of a class, nested classes");
        }

        // ---- an instance keeps only its differences ----
        *value(scene, a).values.find<f32>("openAngle") = 45.0f;
        value(scene, a).values.find<std::vector<std::string>>("tags")->push_back("red");
        reg.get<LightComponent>(handleOf(scene, a)).color = { 1.0f, 0.0f, 0.0f };
        const EntityId sign = scene.createEntity("Sign", childOf(scene, a, "Panel"));
        reg.emplace<RotatorComponent>(sign).degreesPerSecond = 77.0f;
        scene.destroyEntity(childOf(scene, childOf(scene, a, "Lamp"), "Bulb"));
        const std::string text = scene.serialize(&assets.resolver());
        const usize plain = [&] {
            Scene copy;
            (void)copy.deserialize(text, &assets.resolver());
            const std::vector<EntityId> all = copy.registry().entities();
            for (const EntityId r : all) if (copy.registry().has<ClassInstanceComponent>(r)) ClassLibrary::unlink(copy, r);
            return copy.serialize(&assets.resolver()).size();
        }();
        const JsonValue saved = lib.save(scene, b);
        check(!saved.contains("children") && !saved.contains("values") && saved["components"].size() == 1 && saved["components"]["Transform"].size() == 1 && text.size() * 2 < plain,
              "T21.1: an unchanged instance saves its place only");
        Scene loaded;
        bool same = loaded.deserialize(text, &assets.resolver()) && loaded.entityCount() == scene.entityCount() && loaded.serialize(&assets.resolver()) == text;
        const EntityId a2 = loaded.findByUuid(scene.uuid(a));
        same = same && loaded.isValid(a2) && *value(loaded, a2).values.find<f32>("openAngle") == 45.0f && value(loaded, a2).values.find<std::vector<std::string>>("tags")->size() == 3 &&
               loaded.registry().get<LightComponent>(handleOf(loaded, a2)).color.y == 0.0f && loaded.uuid(handleOf(loaded, a2)) == scene.uuid(handleOf(scene, a)) &&
               loaded.registry().get<RotatorComponent>(loaded.findByName("Sign")).degreesPerSecond == 77.0f && !loaded.isValid(childOf(loaded, childOf(loaded, a2, "Lamp"), "Bulb"));
        check(same, "T21.1: changes, added and removed parts survive save/load");

        // ---- a changed class reaches its instances, their own changes stay ----
        std::string changed = kBase;
        changed.replace(changed.find("\"intensity\": 5, \"range\": 3"), 26, "\"range\": 8, \"color\": [ 0, 0, 1 ]");
        changed.replace(changed.find("\"default\": 90"), 13, "\"default\": 80");
        changed.replace(changed.find("{ \"name\": \"tags\""), 0, "{ \"name\": \"creaks\", \"type\": \"Bool\", \"default\": true }, ");
        const bool set = lib.setClassJson(baseId, changed);
        const u32 updated = lib.refresh(scene);
        const auto &la = reg.get<LightComponent>(handleOf(scene, a)), &lb = reg.get<LightComponent>(handleOf(scene, b));
        check(set && updated == 2 && la.range == 8.0f && lb.range == 8.0f && la.color.x == 1.0f && lb.color.z == 1.0f && lb.intensity == 9.0f &&
              *value(scene, a).values.find<f32>("openAngle") == 45.0f && *value(scene, b).values.find<f32>("openAngle") == 120.0f && *value(scene, b).values.find<bool>("creaks") &&
              scene.isValid(sign) && scene.find(*value(scene, a).values.find<EntityRef>("handle")) == handleOf(scene, a), "T21.1: a changed class updates its instances in place");
        check(!lib.setClassJson(baseId, "{ broken") && lib.find(leafId), "T21.1: a broken text is refused");

        // ---- copies, new classes from entities, missing classes ----
        const EntityId copy = scene.duplicate(a, &assets.resolver());
        check(scene.find(*value(scene, copy).values.find<EntityRef>("handle")) == handleOf(scene, copy) && *value(scene, copy).values.find<f32>("openAngle") == 45.0f,
              "T21.1: references in a copy point into the copy");
        const u64 redId = addText(assets, "selftest://RedDoor", lib.describe(scene, a, "RedDoor"));
        const EntityId red = lib.spawn(scene, redId, { 5.0, 0.0, 0.0 });
        check(scene.isValid(red) && lib.find(redId)->isA(leafId) && *value(scene, red).values.find<f32>("openAngle") == 45.0f && scene.isValid(childOf(scene, childOf(scene, red, "Panel"), "Sign")) &&
              reg.get<LightComponent>(handleOf(scene, red)).color.y == 0.0f && scene.find(*value(scene, red).values.find<EntityRef>("handle")) == handleOf(scene, red),
              "T21.1: a class made from a changed instance");
        const std::string lost = R"({"format":"AcheronScene","version":1,"entities":[{"uuid":"00000000000000aa","name":"Lost","class":"selftest://Later","values":{"x":4}}]})";
        Scene waiting;
        (void)waiting.deserialize(lost, &assets.resolver());
        const JsonValue kept = JsonValue::parse(waiting.serialize(&assets.resolver())).value();
        const bool keptText = kept["entities"][usize{ 0 }]["values"]["x"].asInt() == 4;
        (void)addText(assets, "selftest://Later", R"({ "format": "AcheronClass", "version": 1, "name": "Later", "properties": [ { "name": "x", "type": "Int" } ] })");
        const u32 back = lib.refresh(waiting);
        const EntityId later = waiting.findByUuid(0xAA);
        check(keptText && back == 1 && waiting.isValid(later) && *value(waiting, later).values.find<i32>("x") == 4, "T21.1: an instance waits for its missing class");
        (void)addText(assets, "selftest://Loop", R"({ "format": "AcheronClass", "version": 1, "name": "Loop", "children": [ { "id": "x", "class": "selftest://Loop2" } ] })");
        const u64 loop = addText(assets, "selftest://Loop2", R"({ "format": "AcheronClass", "version": 1, "name": "Loop2", "parent": "selftest://Loop" })");
        const auto looped = lib.find(loop);
        check(!looped || looped->root.children.empty(), "T21.1: a class inside of itself is caught");

        // ---- parts as instances of their own, resetting, drafts ----
        {
            Scene s;
            const EntityId d = lib.spawn(s, leafId, {});
            const EntityId lamp = childOf(s, d, "Lamp");
            const auto* light = reflect::TypeRegistry::instance().find("Light");
            const EntityId handle = handleOf(s, d);
            s.registry().get<LightComponent>(handle).range = 1.0f;
            const Origin before = ClassLibrary::origin(s, handle, *light, *light->field("range"));
            ClassLibrary::resetField(s, handle, *light, *light->field("range"));
            check(before == Origin::Changed && s.registry().get<LightComponent>(handle).range == 8.0f && ClassLibrary::origin(s, handle, *light, *light->field("range")) == Origin::Inherited,
                  "T21.2: a changed value is seen and goes back to the class");
            ClassLibrary::unlink(s, d);
            const JsonValue alone = lib.save(s, lamp);
            check(!s.registry().has<ClassInstanceComponent>(d) && ClassLibrary::instanceRoot(s, lamp) == lamp && alone["values"].size() == 1 && !alone.contains("children"),
                  "T21.2: a nested instance stays one when the outer one is unlinked");

            Scene stageScene;
            ClassDraft draft;
            const EntityId root = ClassDraft::open(assets, stageScene, leafId, draft);
            const auto again = JsonValue::parse(draft.text(assets, stageScene));
            check(again && (*again)["parent"].asString() == "selftest://Mid" && (*again)["properties"].size() == 1 && (*again)["removed"].size() == 1 && (*again)["children"].size() == 2 &&
                  !again->contains("values") && (*again)["children"][usize{ 1 }]["class"].asString() == "selftest://Lamp", "T21.2: an unchanged draft gives the class back");
            // new part, new property that points to it, undo-like reload in between
            const EntityId bell = stageScene.createEntity("Bell", childOf(stageScene, root, "Panel"));
            stageScene.registry().emplace<LightComponent>(bell).range = 2.0f;
            *value(stageScene, root).values.find<bool>("locked") = false;
            draft.bake(assets, stageScene);
            JsonValue::Object head = draft.head(assets);
            JsonValue::Array properties = head["properties"].asArray();
            properties.push_back(JsonValue::parse(R"({ "name": "bell", "type": "Entity" })").value());
            head["properties"] = JsonValue(std::move(properties));
            draft.setHead(assets, stageScene, std::move(head));
            const EntityId r1 = draft.root(stageScene);
            value(stageScene, r1).values.find<EntityRef>("bell")->uuid = stageScene.uuid(bell);
            const bool reloaded = stageScene.deserialize(stageScene.serialize(&assets.resolver()), &assets.resolver());
            const std::string belled = draft.text(assets, stageScene);
            const u64 newId = addText(assets, "selftest://Belled", belled);
            draft.close(assets);
            const EntityId made = lib.spawn(s, newId, {});
            const EntityId madeBell = s.isValid(made) ? childOf(s, childOf(s, made, "Panel"), "Bell") : ecs::kNullEntity;
            check(reloaded && belled.find("node:Panel/Bell") != std::string::npos && s.isValid(madeBell) && s.registry().get<LightComponent>(madeBell).range == 2.0f && s.find(*value(s, made).values.find<EntityRef>("bell")) == madeBell &&
                  !*value(s, made).values.find<bool>("locked"), "T21.2: a draft with a new part and a new property");
        }

        // ---- messages and update rates ----
        Scene stage;
        g_record = {};
        const EntityId one = lib.spawn(stage, midId, {}), two = lib.spawn(stage, midId, { 1.0, 0.0, 0.0 }), distant = lib.spawn(stage, midId, { 500.0, 0.0, 0.0 });
        stage.name(one) = "one";
        stage.name(two) = "two";
        stage.name(distant) = "far";
        stage.updateTransforms();
        EntityRuntime run;
        const MessageType lateType = run.declareMessage("late", 50), early = run.declareMessage("early", -50), ping = run.declareMessage("ping"), vanish = run.declareMessage("vanish", 99);
        i32 answer = 0;
        run.listen(run.declareMessage("pong"), 0, [&](const Message& m) { answer = m.get<i32>(0); });
        run.begin(stage, assets);
        const Viewer eye{ {}, { 0.0f, 0.0f, 1.0f }, -1.0f };
        for (u32 i = 0; i < 70; ++i) run.tick(0.1f, { &eye, 1 });
        check(g_record.events.size() == 3 && run.stats().asleep == 1 && std::abs(g_record.seconds - 14.0) < 0.35, "T21.1: near entities update, far ones sleep");
        g_record.events.clear();
        run.send(one, two, lateType);
        run.send(one, two, ping, { 41 });
        run.send(one, two, early);
        run.send(one, two, lateType, {}, 0.25f);
        run.tick(0.1f, { &eye, 1 });
        check(g_record.events == std::vector<std::string>{ "early", "ping", "late", "pong" } && answer == 42, "T21.1: messages arrive in their declared order, answers too");
        run.tick(0.1f, { &eye, 1 });
        run.tick(0.1f, { &eye, 1 });
        check(g_record.events.size() == 5 && g_record.events.back() == "late", "T21.1: a delayed message");
        run.send(one, distant, early);
        run.send(one, two, vanish);
        run.tick(0.1f, { &eye, 1 });
        check(run.stats().asleep == 0 && !stage.isValid(two) && g_record.events.back() == "stop two", "T21.1: a message wakes a sleeper; entities end after the tick");
        for (u32 i = 0; i < 1000; ++i) (void)run.spawn(midId, { 20.0 + 0.07 * i, 0.0, 0.0 });
        u32 least = ~0u, most = 0;
        for (u32 i = 0; i < 200; ++i)
        {
            run.tick(1.0f / 60.0f, { &eye, 1 });
            if (i < 100) continue;
            least = (std::min)(least, run.stats().updated);
            most  = (std::max)(most, run.stats().updated);
        }
        check(most < 400 && most - least < most / 3 + 4, std::format("T21.1: 1000 entities take turns ({} to {} per frame)", least, most).c_str());
        g_record.events.clear();
        run.end();
        check(g_record.events.size() == 1002, "T21.1: every logic is stopped at the end");
        const std::vector<u64> all = assets.entityClasses();
        for (const u64 id : all) if (assets.pathOf(id).starts_with("selftest://")) assets.removeClass(id);
    }

    void spawnBenchEntities(world::Scene& scene, content::AssetDatabase& assets, u32 count, bool script)
    {
        LogicRegistry::instance().add("BenchLogic", [] { return std::make_unique<BenchLogic>(); });
        const u64 id = addText(assets, "generated://BenchEntity", std::format(R"({{ "format": "AcheronClass", "version": 1, "name": "BenchEntity",
            "settings": {{ "logic": "BenchLogic" }}, "properties": [ {{ "name": "speed", "type": "Float", "default": 1 }} ],
            "components": {{ "Transform": {{ "scale": [ 0.4, 0.4, 0.4 ] }}, "MeshRenderer": {{ "mesh": "{}" }} }} }})", assets.pathOf(assets.cube)));
        if (script)  // --script-bench: what a small machine in a game does every frame
        {
            content::ScriptAsset s{};
            s.source = R"(
                property speed : Float = 60
                property height : Float = 0.5
                var angle = 0
                var state = "turning"
                var left = 1
                on update(dt) {
                    left -= dt
                    if (left <= 0) {
                        left = 1
                        state = state == "turning" ? "resting" : "turning"
                    }
                    if (state == "turning") {
                        angle = (angle + speed * dt) % 360
                        Transform.rotation = vec3(0, angle, 0)
                    }
                    Transform.position.y = 0.6 + height * abs(sin(angle * 0.05))
                }
            )";
            (void)assets.addScript("generated://Bench.achscript", std::move(s));
            (void)assets.classLibrary().setClassJson(id, std::format(R"({{ "format": "AcheronClass", "version": 1, "name": "BenchEntity",
                "settings": {{ "logic": "generated://Bench.achscript", "updateSleep": 0 }},
                "components": {{ "Transform": {{ "scale": [ 0.4, 0.4, 0.4 ] }}, "MeshRenderer": {{ "mesh": "{}" }} }} }})", assets.pathOf(assets.cube)));
        }
        const u32 side = static_cast<u32>(std::ceil(std::sqrt(static_cast<f32>(count))));
        for (u32 i = 0; i < count; ++i)  // one every 10 m
            (void)assets.classLibrary().spawn(scene, id, { 10.0 * (static_cast<f64>(i % side) - side * 0.5), 0.6, 10.0 * (static_cast<f64>(i / side) - side * 0.5) });
        scene.updateTransforms();
    }
}
