#include <Acheron/Script/ScriptRuntime.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/Story/Story.h>
#include "ScriptVm.h"
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace acheron::script
{
    using namespace content;
    using namespace world;

    // =================================================================================
    // Built-in Example Scripts & File Loader
    // =================================================================================
    BuiltinScriptIds registerBuiltinScripts(AssetDatabase& assets)
    {
        BuiltinScriptIds ids{};
        {
            ScriptAsset s{};
            s.name   = "Orbit & Bob";
            s.source = R"(// Orbits around initial position. paramA = radius, paramB = speed
var origin = vec3(0, 0, 0);
var angle = 0;

fn onStart() {
    origin = getPos();
}

fn onUpdate(dt) {
    angle = angle + dt * paramB();
    var r = paramA();
    var p = vec3(origin.x + cos(angle) * r, origin.y + sin(angle * 2.0) * 0.35, origin.z + sin(angle) * r);
    setPos(p);
    rotate(vec3(0, 1, 0), dt * 45.0);
}
)";
            ids.orbit = assets.addScript("builtin://script/orbit", std::move(s));
        }
        {
            ScriptAsset s{};
            s.name   = "Physics Bouncer";
            s.source = R"(// Applies upward physics hops on a timer and plays a chime on impact
var timer = 0;

fn onUpdate(dt) {
    timer = timer + dt;
    if (timer >= max(paramA(), 0.5)) {
        timer = 0;
        addImpulse(vec3(0, paramB() * 7.0, 0));
    }
}

fn onCollision(other, speed) {
    if (speed > 2.5) {
        playSound("builtin://audio/chime", clamp(speed * 0.1, 0.15, 0.85));
    }
}
)";
            ids.bouncer = assets.addScript("builtin://script/bouncer", std::move(s));
        }
        {
            ScriptAsset s{};
            s.name   = "Beacon Pulse";
            s.source = R"(// Rotates entity and triggers periodic GPU particle bursts
var pulse = 0;

fn onUpdate(dt) {
    rotate(vec3(0, 1, 0), dt * 60.0 * paramB());
    pulse = pulse + dt;
    if (pulse >= max(paramA(), 0.4)) {
        pulse = 0;
        emitBurst(25);
    }
}
)";
            ids.beacon = assets.addScript("builtin://script/beacon", std::move(s));
        }
        return ids;
    }

    static bool readScriptFile(ScriptAsset& s)
    {
        std::ifstream f(s.filePath, std::ios::binary);
        if (!f) return false;
        std::stringstream ss;
        ss << f.rdbuf();
        s.source = ss.str();
        std::error_code ec;
        s.lastWrite   = std::filesystem::last_write_time(s.filePath, ec);
        s.hasFileTime = !ec;
        return true;
    }

    u64 loadScriptFile(AssetDatabase& assets, const std::string& path)
    {
        ScriptAsset s{};
        s.name     = std::filesystem::path(path).stem().string();
        s.filePath = path;
        if (!readScriptFile(s))
        {
            if (!std::filesystem::path(path).is_relative()) return 0;
            s.filePath = assets.contentRoot() + path;
            if (!readScriptFile(s)) return 0;
        }
        return assets.addScript(path, std::move(s));
    }

    // =================================================================================
    // Scripts of ScriptComponents. Classes use ScriptLogic.cpp; both run on the same machine.
    // =================================================================================
    struct ScriptRuntime::Impl
    {
        struct Entry { u64 sourceHash{ 0 }; std::unique_ptr<ScriptInstance> instance; bool started{ false }; };
        std::unordered_map<u64, Entry> entries;                                 // by uuid
        std::unordered_map<u64, std::shared_ptr<const Program>> programs;  // by hash of the text: entities with the same script share it

        static ScriptHost hostOf(const ScriptContext& ctx, std::vector<ecs::EntityId>& doomed) { return { ctx.scene, ctx.assets, ctx.audio, ctx.input, nullptr, ctx.playTime, &doomed, ctx.cameraForward }; }

        // Null: there is nothing to run, or it does not compile (see ScriptComponent::lastError).
        Entry* ensure(ScriptHost& host, ecs::EntityId e, ScriptComponent& sc)
        {
            const std::string* src = nullptr;
            if (!sc.inlineSource.empty()) src = &sc.inlineSource;
            else if (const ScriptAsset* asset = host.assets && sc.script.id ? host.assets->script(sc.script.id) : nullptr) src = &asset->source;
            if (!src || src->empty()) { sc.compiled = false; sc.lastError.clear(); return nullptr; }

            Entry& entry = entries[host.scene->uuid(e)];
            const u64 h = hashBytes(src->data(), src->size());
            if (entry.sourceHash == h) { sc.compiled = entry.instance != nullptr; }
            else
            {
                entry = {};
                entry.sourceHash = h;
                auto& program = programs[h];
                std::string error;
                if (!program) program = compileProgram({ { "", src } }, nullptr, error);
                sc.compiled  = program != nullptr;
                sc.lastError = error;
                if (!program) ACH_LOG_ERROR("Script", "[{}] Compile error: {}", host.scene->name(e), error);
                else
                {
                    sc.compiledHash = h;
                    entry.instance  = std::make_unique<ScriptInstance>(program, e);
                    entry.instance->params[0] = sc.paramA;
                    entry.instance->params[1] = sc.paramB;
                    entry.instance->setup(host);
                }
            }
            if (!entry.instance) return nullptr;
            entry.instance->rename(e);
            entry.instance->params[0] = sc.paramA;
            entry.instance->params[1] = sc.paramB;
            return &entry;
        }

        static bool call(ScriptHost& host, ScriptInstance& i, const char* function, const char* event, std::span<const Value> args)
        {
            const Program& p = i.program();
            if (const auto h = p.layers[0].handlers.find(event); h != p.layers[0].handlers.end()) return i.run(host, h->second.code, args);
            const auto f = p.functions.find(function);
            return f == p.functions.end() || i.run(host, f->second, args);
        }

        static void start(ScriptHost& host, Entry& entry)
        {
            if (entry.started) return;
            entry.started = true;
            (void)call(host, *entry.instance, "onStart", "start", {});
        }

        static void destroy(Scene& scene, const std::vector<ecs::EntityId>& doomed) { for (const ecs::EntityId e : doomed) if (scene.isValid(e)) scene.destroyEntity(e); }
    };

    ScriptRuntime::ScriptRuntime() : m_impl(std::make_unique<Impl>()) {}
    ScriptRuntime::~ScriptRuntime() = default;

    void ScriptRuntime::reset()
    {
        if (m_impl) m_impl->entries.clear();
        m_stats = {};
    }

    bool ScriptRuntime::validateSource(const std::string& source, std::string& outError)
    {
        Script s;
        if (!parseScript(source, s, outError)) return false;
        // The script of a class can only be judged together with the class (compileClass).
        return !s.lenient || compileProgram({ { "", &source } }, nullptr, outError) != nullptr;
    }

    std::vector<std::string> ScriptRuntime::pollHotReload(AssetDatabase& assets)
    {
        std::vector<std::string> reloaded;
        for (const u64 id : assets.scripts())
        {
            ScriptAsset* s = assets.script(id);
            if (!s || s->filePath.empty()) continue;
            std::error_code ec;
            const auto wt = std::filesystem::last_write_time(s->filePath, ec);
            if (ec || (s->hasFileTime && wt == s->lastWrite)) continue;
            const std::string before = s->source;
            if (!readScriptFile(*s)) continue;
            std::string error;
            const bool plan = s->path.ends_with(mind::kPlanExtension);  // T24.2: the minds look for themselves
            if (story::isStoryPath(s->path))  // T24.3: as the stories do
            {
                if (story::checkStoryFile(s->path, s->source, error)) { ++m_stats.hotReloads; reloaded.push_back(s->path); }
                else { ACH_LOG_WARN("Story", "{}: {} (the last version stays in use)", s->path, error); s->source = before; }
                continue;
            }
            const bool read = plan ? mind::readPlan(s->source, error) != nullptr : [&] { Script parsed; return parseScript(s->source, parsed, error); }();
            if (!read)
            {
                ACH_LOG_WARN("Script", "{}: {} (the last version stays in use)", s->path, error);
                s->source = before;
                continue;
            }
            ++m_stats.hotReloads;
            reloaded.push_back(s->path);
            ACH_LOG_INFO("Script", "Hot-reloaded script '{}'", s->filePath);
        }
        return reloaded;
    }

    void ScriptRuntime::beginPlay(const ScriptContext& ctx)
    {
        reset();
        if (!ctx.scene) return;
        std::vector<ecs::EntityId> doomed, scripted;
        ctx.scene->registry().each<ScriptComponent>([&](ecs::EntityId e, ScriptComponent& sc) { if (sc.enabled) scripted.push_back(e); });
        ScriptHost host = Impl::hostOf(ctx, doomed);
        for (const ecs::EntityId e : scripted)
        {
            Impl::Entry* entry = m_impl->ensure(host, e, ctx.scene->registry().get<ScriptComponent>(e));
            if (!entry) continue;
            Impl::start(host, *entry);
            ctx.scene->registry().get<ScriptComponent>(e).lastError = entry->instance->error();
        }
        Impl::destroy(*ctx.scene, doomed);
    }

    void ScriptRuntime::tick(const ScriptContext& ctx, f32 dt, const std::vector<physics::CollisionEvent>& collisions)
    {
        if (!ctx.scene) return;
        u32 active = 0, errors = 0;
        std::vector<ecs::EntityId> doomed, scripted;
        // Gathered first: a script may make entities.
        ctx.scene->registry().each<ScriptComponent>([&](ecs::EntityId e, ScriptComponent& sc) { if (sc.enabled) scripted.push_back(e); });
        ScriptHost host = Impl::hostOf(ctx, doomed);
        const Value seconds(dt);
        for (const ecs::EntityId e : scripted)
        {
            Impl::Entry* entry = m_impl->ensure(host, e, ctx.scene->registry().get<ScriptComponent>(e));
            if (entry)
            {
                ++active;
                Impl::start(host, *entry);
                entry->instance->resume(host);
                (void)Impl::call(host, *entry->instance, "onUpdate", "update", { &seconds, 1 });
            }
            ScriptComponent& sc = ctx.scene->registry().get<ScriptComponent>(e);
            if (entry && !entry->instance->error().empty()) sc.lastError = entry->instance->error();
            if (!sc.lastError.empty()) ++errors;
        }

        for (const physics::CollisionEvent& c : collisions)
        {
            const auto notify = [&](ecs::EntityId self, ecs::EntityId other) {
                const ScriptComponent* sc = ctx.scene->isValid(self) ? ctx.scene->registry().tryGet<ScriptComponent>(self) : nullptr;
                if (!sc || !sc->enabled) return;
                const auto it = m_impl->entries.find(ctx.scene->uuid(self));
                if (it == m_impl->entries.end() || !it->second.instance) return;
                const Value args[2] = { ctx.scene->isValid(other) ? ctx.scene->name(other) : std::string("Terrain"), c.impactSpeed };
                (void)Impl::call(host, *it->second.instance, "onCollision", "collision", args);
            };
            notify(c.entityA, c.entityB);
            notify(c.entityB, c.entityA);
        }
        Impl::destroy(*ctx.scene, doomed);
        m_stats.activeScripts = active;
        m_stats.errorCount    = errors;
    }
}
