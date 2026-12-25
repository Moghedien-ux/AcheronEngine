#include <Acheron/Script/ScriptLogic.h>
#include "ScriptVm.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Scene.h>
#include <format>
#include <limits>

namespace acheron::script
{
    using entity::EntityContext;
    using entity::EntityLogic;
    using entity::Message;

    bool scriptProperties(const std::string& source, JsonValue::Array& out, std::string& error)
    {
        Script s;
        if (!parseScript(source, s, error)) return false;
        out = std::move(s.properties);
        return true;
    }

    namespace
    {
        // Kept in EntityClass::compiled.
        struct Compiled { std::shared_ptr<const Program> program; std::string error; };

        const Compiled& compiledOf(content::AssetDatabase& assets, const entity::EntityClass& cls)
        {
            if (!cls.compiled)
            {
                auto c = std::make_shared<Compiled>();
                std::vector<ScriptSource> sources;
                for (const std::string& logic : cls.logic)
                {
                    if (!isScriptPath(logic)) continue;
                    const content::ScriptAsset* s = assets.script(assets.resolve(logic, reflect::AssetKind::Script));
                    if (!s) { c->error = std::format("there is no script '{}'", logic); break; }
                    sources.push_back({ logic, &s->source });
                }
                if (c->error.empty()) c->program = compileProgram(sources, &cls, c->error, scriptDebugger().graphs);
                if (!c->program) ACH_LOG_WARN("Script", "'{}': {}", cls.path, c->error);
                cls.compiled = std::move(c);
            }
            return *static_cast<const Compiled*>(cls.compiled.get());
        }

        // One script of a class. All scripts of an entity share one instance: one set of variables.
        class ScriptLogic final : public EntityLogic
        {
        public:
            ScriptLogic(std::shared_ptr<ScriptInstance> instance, u32 layer) : m_instance(std::move(instance)), m_layer(layer) {}

            [[nodiscard]] ScriptInstance& instance() const { return *m_instance; }
            [[nodiscard]] const std::shared_ptr<ScriptInstance>& shared() const { return m_instance; }

            void prepare(EntityContext& ctx) override
            {
                if (m_layer != 0 || m_ready) return;
                m_ready = true;
                m_instance->rename(ctx.self);
                m_instance->random ^= static_cast<u32>(ctx.scene.uuid(ctx.self));
                ScriptHost host = hostOf(ctx);
                m_instance->setup(host);
            }
            void start(EntityContext& ctx) override { event(ctx, "start", {}); }
            void stop(EntityContext& ctx) override { event(ctx, "stop", {}); }
            void update(EntityContext& ctx, f32 dt) override { const Value v(dt); event(ctx, "update", { &v, 1 }); }
            void message(EntityContext& ctx, const Message& m) override
            {
                const Layer::Handler* h = handler(ctx, m.type);
                if (!h) return;
                ScriptHost host = hostOf(ctx);
                Value values[4];
                for (usize i = 0; i < m.values.size(); ++i) values[i] = fromMessage(host, m.values[i]);
                (void)m_instance->run(host, h->code, values, m.from);
                ctx.runtime.wake(ctx.self, m_instance->nextDue());
            }
            void timer(EntityContext& ctx) override
            {
                if (m_layer != 0 || !m_instance->waiting()) return;
                ScriptHost host = hostOf(ctx);
                m_instance->resume(host);
                ctx.runtime.wake(ctx.self, m_instance->nextDue());
            }
            [[nodiscard]] bool wantsUpdate() const override { return layer().handlers.contains("update"); }
            [[nodiscard]] bool replaces(const EntityContext& ctx, entity::Event e, entity::MessageType type) const override
            {
                if (e == entity::Event::Message) { const Layer::Handler* h = handler(ctx, type); return h && h->replaces; }
                const auto it = layer().handlers.find(e == entity::Event::Start ? "start" : (e == entity::Event::Stop ? "stop" : "update"));
                return it != layer().handlers.end() && it->second.replaces;
            }
            void save(const EntityContext& ctx, JsonValue::Object& out) const override { if (m_layer == 0) m_instance->save(hostOf(ctx), out); }
            void load(EntityContext& ctx, const JsonValue& saved) override
            {
                if (m_layer != 0) return;
                m_instance->load(hostOf(ctx), saved);
                ctx.runtime.wake(ctx.self, m_instance->nextDue());
            }
            [[nodiscard]] bool interrupted() override { return m_layer == 0 && m_instance->takeLost(); }
            [[nodiscard]] bool handles(const EntityContext& ctx, entity::MessageType type) const override { return handler(ctx, type) != nullptr; }
            [[nodiscard]] bool beginTask(EntityContext& ctx, std::string_view function, std::span<const entity::MessageValue> args) override
            {
                const auto f = m_instance->program().functions.find(std::string(function));
                if (f == m_instance->program().functions.end()) return false;
                ScriptHost host = hostOf(ctx);
                Value values[4];
                const usize n = (std::min)(args.size(), std::size(values));
                for (usize i = 0; i < n; ++i) values[i] = fromMessage(host, args[i]);
                m_instance->beginTask(host, f->second, { values, n });
                ctx.runtime.wake(ctx.self, m_instance->nextDue());
                return true;
            }
            [[nodiscard]] entity::TaskState taskState() const override { return m_instance->taskState(); }
            bool endTask(EntityContext& ctx, std::string_view task, std::string_view how) override
            {
                if (m_instance->taskState() == entity::TaskState::None) return false;
                m_instance->endTask();
                const auto f = m_instance->program().functions.find("endTask");
                if (f == m_instance->program().functions.end()) return true;
                ScriptHost host = hostOf(ctx);
                const Value values[2] = { Value(task), Value(how) };
                (void)m_instance->run(host, f->second, values);
                ctx.runtime.wake(ctx.self, m_instance->nextDue());
                return true;
            }
            [[nodiscard]] bool read(const EntityContext& ctx, std::string_view what, entity::MessageValue& out) const override
            {
                const ScriptHost host = hostOf(ctx);
                if (const Value* v = m_instance->variable(what)) { out = toMessage(host, *v); return true; }
                const auto* i = ctx.scene.registry().tryGet<entity::ClassInstanceComponent>(ctx.self);
                const reflect::FieldInfo* f = i && i->values.type() ? i->values.type()->field(std::string(what)) : nullptr;
                if (!f) return false;
                out = toMessage(host, readField(host, makeFieldRef(nullptr, *f), i->values.data()));
                return true;
            }
            void adopt(EntityContext& ctx, EntityLogic& before) override
            {
                auto* old = dynamic_cast<ScriptLogic*>(&before);
                if (!old || m_layer != 0) return;
                prepare(ctx);  // new variables get their starting values
                m_instance->adopt(old->instance());
            }

        private:
            static ScriptHost hostOf(const EntityContext& ctx) { return { &ctx.scene, &ctx.assets, ctx.runtime.audio, ctx.input, &ctx.runtime, ctx.runtime.time(), nullptr, ctx.runtime.cameraForward }; }
            [[nodiscard]] const Layer& layer() const { return m_instance->program().layers[m_layer]; }
            void event(EntityContext& ctx, const char* which, std::span<const Value> args)
            {
                const auto it = layer().handlers.find(which);
                if (it == layer().handlers.end()) return;
                ScriptHost host = hostOf(ctx);
                (void)m_instance->run(host, it->second.code, args);
                ctx.runtime.wake(ctx.self, m_instance->nextDue());
            }
            [[nodiscard]] const Layer::Handler* handler(const EntityContext& ctx, entity::MessageType type) const
            {
                const auto it = layer().handlers.find(ctx.runtime.messageName(type));
                return it == layer().handlers.end() ? nullptr : &it->second;
            }

            std::shared_ptr<ScriptInstance> m_instance;
            u32 m_layer{ 0 };
            bool m_ready{ false };
        };
    }

    bool compileClass(content::AssetDatabase& assets, const entity::EntityClass& cls, std::string& error)
    {
        error = compiledOf(assets, cls).error;
        return error.empty();
    }

    std::unique_ptr<EntityLogic> makeScriptLogic(content::AssetDatabase& assets, const std::shared_ptr<const entity::EntityClass>& cls, u32 layer, EntityLogic* below)
    {
        const Compiled& c = compiledOf(assets, *cls);
        if (!c.program) return nullptr;
        std::shared_ptr<ScriptInstance> instance;
        for (EntityLogic* l = below; l && !instance; l = l->below.get()) if (auto* s = dynamic_cast<ScriptLogic*>(l)) instance = s->shared();
        if (!instance) instance = std::make_shared<ScriptInstance>(c.program, ecs::kNullEntity);
        instance->below[layer] = below;
        return std::make_unique<ScriptLogic>(std::move(instance), layer);
    }

    ScriptInstance* instanceOf(const entity::EntityRuntime& runtime, ecs::EntityId e)
    {
        for (EntityLogic* l = runtime.logicOf(e); l; l = l->below.get()) if (auto* s = dynamic_cast<ScriptLogic*>(l)) return &s->instance();
        return nullptr;
    }

    const Value* scriptVariable(const entity::EntityRuntime& runtime, ecs::EntityId e, std::string_view name)
    {
        ScriptInstance* i = instanceOf(runtime, e);
        return i ? i->variable(name) : nullptr;
    }

    bool graphTrace(const entity::EntityRuntime& runtime, ecs::EntityId e, std::string_view path, GraphTrace& out)
    {
        out.nodes.clear();
        out.values.clear();
        const ScriptInstance* i = instanceOf(runtime, e);
        if (!i) return false;
        out.now = runtime.time();
        const Program& p = i->program();
        bool found = false;
        for (usize n = 0; n < p.nodes.size(); ++n)
        {
            if (p.layers[p.nodes[n].layer].path != path) continue;
            found = true;
            f64& t = out.nodes.try_emplace(p.nodes[n].node, -1e30).first->second;  // a node may be there twice, where ways part and meet
            t = (std::max)(t, i->nodeTimes()[n]);
        }
        for (usize n = 0; n < p.watches.size(); ++n)
            if (p.layers[p.watches[n].layer].path == path && i->watched()[n].time > -1e29)
                out.values[{ p.watches[n].node, p.watches[n].pin }] = { i->watched()[n].value.toString(), i->watched()[n].time };
        return found;
    }

    std::string scriptTemplate(const std::string& className)
    {
        return std::format(R"(// {0}
property speed : Float = 45 (min 0, max 360, tooltip "Degrees per second")

var turned = 0

on start() {{
    log("{0} is here")
}}

on update(dt) {{
    rotate(vec3(0, 1, 0), speed * dt)
    turned += speed * dt
}}

// send door.interact(self) from another script calls this
on interact(from) {{
    speed = 0
    wait 1
    speed = 90
}}
)", className);
    }
}
