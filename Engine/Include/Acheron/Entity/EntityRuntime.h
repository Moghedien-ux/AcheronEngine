#pragma once
// =====================================================================================
// Running entities (T21.1): logic, messages and update rates.
//
//   * EntityLogic: what an instance of a class does. C++ logic registers in the LogicRegistry; scripts and graphs (T21.3,
//     T21.4) use the same interface.
//   * Messages: declared once with an order. What is sent during a frame arrives in that frame, sorted by the order of its
//     type and then by when it was sent, never by where an entity happens to lie in memory.
//   * Update rates: every frame near a viewer, then every 2nd, 4th ... 32nd frame, asleep beyond the class's sleep distance.
//     Each rate has as many lists as frames in its period and one list is walked per frame, so the work is even and sleeping
//     entities cost next to nothing. A message wakes a sleeper.
//   * Inheritance (T21.3): a class can have its own logic on top of its parent's, each in script or in C++. They form a chain;
//     an event goes to the parent's logic first, unless the own one replaces it.
// =====================================================================================

#include <Acheron/Entity/EntityClass.h>
#include <Acheron/Game/Facts.h>
#include <Acheron/Net/NetServices.h>
#include <array>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace acheron::platform { struct InputState; }
namespace acheron { class JobSystem; }
namespace acheron::audio { class SpatialAudio; }
namespace acheron::world { struct BreakEvent; }
namespace acheron::game { class GameServices; }
namespace acheron::mind { class MindSystem; }
namespace acheron::story { class StorySystem; }

namespace acheron::entity
{
    class EntityRuntime;

    using MessageValue = std::variant<std::monostate, bool, i32, f32, Vec3, DVec3, std::string, reflect::EntityRef, reflect::AssetRef>;
    using MessageType  = u32;  // index into the declared types

    struct Message
    {
        MessageType type{ 0 };
        EntityId from{ ecs::kNullEntity };
        EntityId to{ ecs::kNullEntity };  // null: only the listeners
        std::array<MessageValue, 4> values{};
        template <typename T>
        [[nodiscard]] T get(usize i, T fallback = {}) const
        {
            if (i >= values.size()) return fallback;
            if (const T* v = std::get_if<T>(&values[i])) return *v;
            if constexpr (std::is_arithmetic_v<T>)  // scripts have one kind of number
            {
                if (const auto* n = std::get_if<i32>(&values[i])) return static_cast<T>(*n);
                if (const auto* n = std::get_if<f32>(&values[i])) return static_cast<T>(*n);
                if (const auto* n = std::get_if<bool>(&values[i])) return static_cast<T>(*n);
            }
            return fallback;
        }
    };

    struct EntityContext
    {
        EntityRuntime& runtime;
        world::Scene& scene;
        content::AssetDatabase& assets;
        EntityId self;
        const platform::InputState* input{ nullptr };  // null while the player cannot act
        [[nodiscard]] world::TransformComponent& transform() const { return scene.transform(self); }
        [[nodiscard]] EntityId part(std::string_view path) const { return ClassLibrary::part(scene, self, path); }
        // A property of the class, or null. Do not keep the pointer: components move when entities are made.
        template <typename T>
        [[nodiscard]] T* property(std::string_view name) const
        {
            auto* i = scene.registry().tryGet<ClassInstanceComponent>(self);
            return i ? i->values.find<T>(name) : nullptr;
        }
    };

    enum class Event : u8 { Start, Update, Message, Stop };
    enum class TaskState : u8 { None, Running, Done, Failed };
    struct LogicInfo;

    class EntityLogic
    {
    public:
        virtual ~EntityLogic() = default;
        // Before start and again after a reload: the place to declare messages and to keep their types.
        virtual void prepare(EntityContext&) {}
        virtual void start(EntityContext&) {}
        virtual void update(EntityContext&, f32 /*seconds since its last update*/) {}
        virtual void message(EntityContext&, const Message&) {}
        virtual void stop(EntityContext&) {}
        virtual void timer(EntityContext&) {}  // the time given to EntityRuntime::wake has come
        [[nodiscard]] virtual bool wantsUpdate() const { return true; }  // asked once, after start
        // True: the logic of the parent class does not get this event. Call below->dispatch...() to pass it on anyway.
        [[nodiscard]] virtual bool replaces(const EntityContext&, Event, MessageType) const { return false; }
        // This one takes the place of `before`, the chain of an older version. Hidden reflected fields are copied already.
        virtual void adopt(EntityContext&, EntityLogic& /*before*/) {}

        // T21.7, saved games: what it knows and nobody else saves (components, properties and hidden reflected fields are saved).
        virtual void save(const EntityContext&, JsonValue::Object& /*out*/) const {}
        virtual void load(EntityContext&, const JsonValue&) {}
        // Asked once after adopt and load. True: something it was in the middle of is lost, because its code is another one now.
        // Each logic of its chain then gets the message "interrupted", or starts again when it does not know that message.
        [[nodiscard]] virtual bool interrupted() { return false; }
        [[nodiscard]] virtual bool handles(const EntityContext&, MessageType) const { return true; }

        // T24.2, tasks of a plan. False: it has no function of this name. One at a time; false as its result = it failed.
        [[nodiscard]] virtual bool beginTask(EntityContext&, std::string_view /*function*/, std::span<const MessageValue> /*args*/) { return false; }
        [[nodiscard]] virtual TaskState taskState() const { return TaskState::None; }
        // The task is over; `how` is "done", "failed" or "stopped". What it still does ends here. True: it was this one's.
        virtual bool endTask(EntityContext&, std::string_view /*task*/, std::string_view /*how*/) { return false; }
        // A variable or property, for the conditions of a plan.
        [[nodiscard]] virtual bool read(const EntityContext&, std::string_view /*name*/, MessageValue& /*out*/) const { return false; }

        void dispatchStart(EntityContext& ctx) { if (below && !replaces(ctx, Event::Start, 0)) below->dispatchStart(ctx); start(ctx); }
        void dispatchUpdate(EntityContext& ctx, f32 dt) { if (below && !replaces(ctx, Event::Update, 0)) below->dispatchUpdate(ctx, dt); update(ctx, dt); }
        void dispatchMessage(EntityContext& ctx, const Message& m) { if (below && !replaces(ctx, Event::Message, m.type)) below->dispatchMessage(ctx, m); message(ctx, m); }
        void dispatchStop(EntityContext& ctx) { if (below && !replaces(ctx, Event::Stop, 0)) below->dispatchStop(ctx); stop(ctx); }

        std::unique_ptr<EntityLogic> below;     // the logic of the parent class
        std::string name;                       // as in ClassSettings::logic
        std::shared_ptr<const LogicInfo> info;  // of C++ logic
    };

    struct LogicInfo
    {
        std::string name;
        std::function<std::unique_ptr<EntityLogic>()> make;
        // Of a reflected logic: its visible fields are properties of every class that uses it (read from the instance before start
        // and after a reload), its hidden ones are its state and survive a reload.
        reflect::TypeInfo type;
        void* (*object)(EntityLogic&){ nullptr };  // what the offsets of `type` count from
    };

    class LogicRegistry
    {
    public:
        using Factory = std::function<std::unique_ptr<EntityLogic>()>;
        static LogicRegistry& instance();
        static void share(LogicRegistry* host);  // see GameModule.h
        void add(std::string name, Factory factory);  // replaces one of the same name
        // add<DoorLogic>("Door", reflect::TypeBuilder<DoorLogic>("Door", "Door").field("openAngle", &DoorLogic::openAngle).build());
        template <typename T>
        void add(std::string name, reflect::TypeInfo type)
        {
            add(std::make_shared<LogicInfo>(LogicInfo{ std::move(name), [] { return std::make_unique<T>(); }, std::move(type), [](EntityLogic& l) -> void* { return static_cast<T*>(&l); } }));
        }
        void add(std::shared_ptr<const LogicInfo> info);
        void remove(std::string_view name);
        [[nodiscard]] std::shared_ptr<const LogicInfo> find(std::string_view name) const;
        [[nodiscard]] std::unique_ptr<EntityLogic> make(std::string_view name) const;
        [[nodiscard]] std::vector<std::string> names() const;

    private:
        std::vector<std::shared_ptr<const LogicInfo>> m_logic;
    };

    struct Viewer
    {
        DVec3 position{};
        Vec3 forward{ 0.0f, 0.0f, 1.0f };
        f32 cosHalfAngle{ 0.0f };  // of a cone around the picture; -1 = sees all around
    };

    struct EntityRuntimeStats
    {
        u32 instances{ 0 }, withLogic{ 0 }, updated{ 0 }, asleep{ 0 };
        u32 timers{ 0 }, reloaded{ 0 };        // reloaded: since play began
        u32 messages{ 0 }, messagesLeft{ 0 };  // left: more rounds of answers than one frame allows, delivered in the next
        f64 milliseconds{ 0.0 };
    };

    // Virtual: called from a game module they still run in the program that owns the entities.
    class EntityRuntime : NonCopyable
    {
    public:
        static constexpr u32 kRates = 6;        // every 1, 2, 4, 8, 16, 32 frames
        static constexpr u32 kSleepCheck = 64;  // frames between two looks at a sleeper
        static constexpr u32 kMaxRounds = 8;    // messages answered by messages within one frame

        virtual ~EntityRuntime() { reset(); }
        // Play starts. `saved`: from saveState(); entities it knows go on where they were instead of starting.
        void begin(world::Scene& scene, content::AssetDatabase& assets, const JsonValue* saved = nullptr);
        [[nodiscard]] JsonValue saveState(JobSystem* jobs = nullptr) const;  // T21.7: logic, messages on their way and the time; between two frames
        // T25.4: these entities (of whole trees) go and come back later. Their logic gets stop() and is forgotten here; what it knew
        // is returned, with messages for them. It has the form of saveState().
        [[nodiscard]] JsonValue leave(const std::vector<EntityId>& trees);
        void arrive(std::shared_ptr<const JsonValue> saved);  // before the next tick, for entities that are in the scene again
        void end();                                                       // logic gets stop()
        void reset();                                                     // forgets everything without calling logic (the scene is gone)
        [[nodiscard]] bool running() const noexcept { return m_scene != nullptr; }
        void tick(f32 dt, std::span<const Viewer> viewers, const platform::InputState* input = nullptr);

        // Safe inside of logic: a new entity starts at the end of the round, a destroyed one goes at the end of the tick.
        virtual EntityId spawn(u64 classId, const DVec3& position, const Quat& rotation = Quat::identity(), EntityId parent = ecs::kNullEntity);
        virtual void destroy(EntityId e);
        [[nodiscard]] virtual EntityLogic* logicOf(EntityId e) const;  // the last one of its chain
        [[nodiscard]] bool asleep(EntityId e) const noexcept;  // too far from every viewer to do anything
        [[nodiscard]] EntityContext contextOf(EntityId e) const { return { const_cast<EntityRuntime&>(*this), *m_scene, *m_assets, e, m_input }; }
        [[nodiscard]] f64 time() const noexcept { return m_time; }  // seconds since begin()
        // EntityLogic::timer is called in the first frame at or after this time, however far away the entity is. Only the
        // earliest one is kept: ask again from there for a later one.
        virtual void wake(EntityId e, f64 time);
        // Both, or the next one above them with logic, get the message "collision" (the other entity, metres per second).
        void collided(EntityId a, EntityId b, f32 speed);
        void jointBroke(EntityId e);  // T25.1: on jointBroken(joint)
        void broke(std::span<const world::BreakEvent> events);  // T25.9: on broken(pieces, point); effects, sounds, and what is gone goes
        // T21.6: once a frame, when poses and transforms are done: messages "animEvent"(name, value) and "hit"(target, point, bone, direction).
        void afterAnimation();
        void overlapped(EntityId trigger, EntityId other, bool entered);  // T21.5: messages "enter"(other) and "leave"(other)

        // Declaring a name again changes its order. Lower orders arrive first.
        virtual MessageType declareMessage(std::string_view name, i32 order = 0);
        [[nodiscard]] const std::string& messageName(MessageType type) const { return m_types[type].name; }
        virtual void send(Message message, f32 delaySeconds = 0.0f);
        void send(EntityId from, EntityId to, MessageType type, std::initializer_list<MessageValue> values = {}, f32 delaySeconds = 0.0f);
        // Systems hear every message of a type before its receiver does, by their own order.
        virtual void listen(MessageType type, i32 order, std::function<void(const Message&)> fn);

        // T21.7: the entity gets every message of this name, whoever it is for.
        virtual void hear(MessageType type, EntityId listener);
        // T21.7: it gets the message "factChanged"(name, value) for these facts; "quest.*" = all that begin like this.
        virtual void watchFacts(std::string pattern, EntityId listener);
        game::Facts facts;                      // T21.7: they outlive begin() and end()
        game::GameServices* game{ nullptr };    // T21.7: saving, loading, levels; may be null

        mind::MindSystem* minds{ nullptr };     // T24.2: senses and plans, at the start of each tick; may be null
        story::StorySystem* story{ nullptr };   // T24.3: quests, conversations, cutscenes, at its end; may be null

        net::NetServices* net{ nullptr };       // T25.8: a game on several computers; null: this one alone

        bool useRates{ true };  // false: every entity every frame, to compare
        audio::SpatialAudio* audio{ nullptr };  // for scripts; may be null
        Vec3 cameraForward{ 0, 0, 1 };          // for what the player steers
        [[nodiscard]] const EntityRuntimeStats& stats() const noexcept { return m_stats; }

    private:
        struct Slot
        {
            EntityId entity{ ecs::kNullEntity };
            std::unique_ptr<EntityLogic> logic;
            std::shared_ptr<const EntityClass> cls;  // that the logic was made for
            f64 lastUpdate{ 0.0 }, awakeUntil{ 0.0 }, wakeAt{ std::numeric_limits<f64>::infinity() };
            f32 updateNear{ 0.0f }, updateSleep{ 0.0f }, updateInterval{ 0.0f };
            u32 rate{ kInvalidIndex }, phase{ 0 }, place{ 0 };  // list and position; rate == kRates: asleep
            bool started{ false }, wantsUpdate{ true };
        };
        struct MessageInfo { std::string name; i32 order{ 0 }; std::vector<std::pair<i32, std::function<void(const Message&)>>> listeners; std::vector<EntityId> hearers; };
        struct Queued { Message message; f64 due{ 0.0 }; };
        struct Wake { f64 time; u64 order; EntityId entity; };

        [[nodiscard]] std::unique_ptr<EntityLogic> makeLogic(const std::shared_ptr<const EntityClass>& cls) const;
        void prepare(EntityLogic& logic, EntityContext& ctx, EntityLogic* before);
        void exchange(u32 slot, const std::shared_ptr<const EntityClass>& cls);
        void useSettings(Slot& s);
        void runTimers();
        void findNew();
        void startNew();
        void removeSlot(u32 slot);
        void place(u32 slot, u32 rate);
        void unplace(u32 slot);
        [[nodiscard]] u32 wantedRate(const Slot& s, std::span<const Viewer> viewers) const;
        void deliver();
        void tell(EntityId to, const Message& m);
        void restore(u32 slot, const JsonValue& saved);
        void restoreMessages(const JsonValue& saved);
        [[nodiscard]] JsonValue stateOf(const Slot& s) const;
        [[nodiscard]] JsonValue messageToJson(const Message& m, f64 due) const;
        void interrupt(EntityLogic& logic, EntityContext& ctx);
        [[nodiscard]] std::vector<u32>& list(u32 rate, u32 phase) { return m_lists[(rate == kRates ? 63u : (1u << rate) - 1u) + phase]; }

        world::Scene* m_scene{ nullptr };
        content::AssetDatabase* m_assets{ nullptr };
        const platform::InputState* m_input{ nullptr };
        f64 m_time{ 0.0 };
        u32 m_frame{ 0 }, m_nextPhase{ 0 };
        u64 m_sceneRevision{ 0 };
        std::vector<Slot> m_slots;
        std::vector<u32> m_freeSlots, m_starting, m_due;
        std::vector<u32> m_slotOf;  // by EntityId::index
        std::array<std::vector<u32>, 63 + kSleepCheck> m_lists;
        u32 m_asleep{ 0 };
        std::vector<MessageInfo> m_types;
        std::vector<Message> m_queue, m_round;
        std::vector<Queued> m_later;
        std::vector<EntityId> m_doomed;
        std::vector<Wake> m_wakes;  // a heap
        u64 m_nextWake{ 0 };
        std::vector<std::pair<std::string, EntityId>> m_factWatchers;
        std::vector<std::shared_ptr<const JsonValue>> m_saved;  // until everybody in it goes on
        EntityRuntimeStats m_stats{};
    };
}
