#pragma once
// Runs the bytecode of ScriptProgram.h (T21.3).
//
// Every call of a handler runs on a Fiber: its own registers and frames. A handler that waits keeps its fiber, everything else
// goes on; the instance knows when it is due. Fibers without a job are used again, so a handler allocates nothing.
#include "ScriptProgram.h"
#include <Acheron/Entity/EntityRuntime.h>
#include <map>

namespace acheron::audio { class SpatialAudio; }

namespace acheron::script
{
    struct ScriptHost
    {
        world::Scene* scene{ nullptr };
        content::AssetDatabase* assets{ nullptr };
        audio::SpatialAudio* audio{ nullptr };
        const platform::InputState* input{ nullptr };
        entity::EntityRuntime* runtime{ nullptr };  // null for scripts of a ScriptComponent
        f64 time{ 0.0 };
        std::vector<ecs::EntityId>* doomed{ nullptr };  // without runtime: what destroy() was called for
        Vec3 cameraForward{ 0, 0, 1 };                  // T21.6: what "forward" means to the player
        bool quiet{ false };  // whoever runs it says what went wrong
    };

    struct Fiber
    {
        struct Frame { const Code* code; u32 at, base; };
        std::vector<Value> registers;
        std::vector<Frame> frames;
        f64 due{ 0.0 };
        ecs::EntityId sender{ ecs::kNullEntity };
        bool nextFrame{ false };
        bool stoppable{ true };  // at a breakpoint; false: somebody waits for the result
        u32 task{ 0 };           // T24.2: belongs to this task of a plan
        bool taskItself{ false };  // its result is the task's
        bool outlives{ false };    // an "after": it still happens when the task has ended
    };

    class ScriptInstance
    {
    public:
        ScriptInstance(std::shared_ptr<const Program> program, ecs::EntityId self);
        ~ScriptInstance();

        void setup(ScriptHost& host);  // the starting values of the variables
        // Runs a function until it returns, waits or fails. A waiting one goes on in resume(). False = failed, see error().
        bool run(ScriptHost& host, u32 code, std::span<const Value> args, ecs::EntityId sender = ecs::kNullEntity, Value* result = nullptr);
        void resume(ScriptHost& host);
        // T24.2: a function as a task of a plan. What it starts with every ends with it; what it
        // starts with after still happens, so that functions which put something right later can be called from a task.
        void beginTask(ScriptHost& host, u32 code, std::span<const Value> args);
        void endTask();
        [[nodiscard]] entity::TaskState taskState() const noexcept { return m_taskState; }
        [[nodiscard]] f64 nextDue() const noexcept { return m_nextDue; }  // infinity: nothing waits
        [[nodiscard]] bool waiting() const noexcept { return !m_waiting.empty(); }

        // Takes over the variables of the same names; what waited is dropped, its code may be gone.
        void adopt(ScriptInstance& before);
        // T21.7: saved games.
        void save(const ScriptHost& host, JsonValue::Object& out) const;
        void load(const ScriptHost& host, const JsonValue& saved);
        [[nodiscard]] bool takeLost() noexcept { return std::exchange(m_lost, false); }  // handlers that waited could not go on

        [[nodiscard]] const Program& program() const noexcept { return *m_program; }
        [[nodiscard]] ecs::EntityId self() const noexcept { return m_self; }
        [[nodiscard]] Value* variable(std::string_view name);
        [[nodiscard]] ecs::EntityId part(ScriptHost& host, std::string_view path) const;
        [[nodiscard]] const std::string& error() const noexcept { return m_error; }
        void clearError() { m_error.clear(); }
        void rename(ecs::EntityId self) noexcept { m_self = self; }

        // For the Studio, by index in Program::nodes and Program::watches: when a node ran last, what its value was.
        struct Watched { Value value; f64 time{ -1e30 }; };
        [[nodiscard]] std::span<const f64> nodeTimes() const noexcept { return m_nodeTimes; }
        [[nodiscard]] std::span<const Watched> watched() const noexcept { return m_watched; }

        std::vector<entity::EntityLogic*> below;  // by layer: the logic of the parent class, for super
        f32 params[2]{};                          // of the ScriptComponent
        u32 random{ 0x12345678u };

    private:
        enum class Outcome : u8 { Done, Waiting, Failed };
        Outcome execute(ScriptHost& host, Fiber& f, Value& result);
        void keep(std::unique_ptr<Fiber> f);
        void finish(std::unique_ptr<Fiber> f, Outcome o, const Value& result);
        void dropWaiting();
        bool stopsAt(const ScriptHost& host, u32 node, bool suspended) const;
        void fail(const ScriptHost& host, const Code& code, u32 at, const std::string& what);

        std::shared_ptr<const Program> m_program;
        ecs::EntityId m_self;
        std::vector<Value> m_variables;
        std::vector<ecs::EntityId> m_parts;
        std::vector<std::unique_ptr<Fiber>> m_waiting;
        f64 m_nextDue;
        bool m_lost{ false };
        u32 m_task{ 0 };  // counts them
        entity::TaskState m_taskState{ entity::TaskState::None };
        std::string m_error;
        std::vector<f64> m_nodeTimes;
        std::vector<Watched> m_watched;
    };

    // The script instance of an entity of a class; null when its logic is no script.
    [[nodiscard]] ScriptInstance* instanceOf(const entity::EntityRuntime& runtime, ecs::EntityId e);

    [[nodiscard]] entity::MessageValue toMessage(const ScriptHost& host, const Value& v);
    [[nodiscard]] Value fromMessage(const ScriptHost& host, const entity::MessageValue& v);
    [[nodiscard]] Value readField(const ScriptHost& host, const FieldRef& f, const void* object);
    // False: a value of this kind does not fit.
    bool writeField(const ScriptHost& host, const FieldRef& f, void* object, const Value& v);
}
