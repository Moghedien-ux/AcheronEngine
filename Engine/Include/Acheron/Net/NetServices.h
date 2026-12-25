#pragma once
// What the entities ask of the network (T25.8). Null in EntityRuntime::net while somebody plays alone. Docs/Gameplay/Phase25.md, section T25.8.
#include <Acheron/ECS/Registry.h>
#include <span>

namespace acheron::entity { struct Message; }
namespace acheron::script { class Value; }

namespace acheron::net
{
    class NetServices
    {
    public:
        virtual ~NetServices() = default;
        [[nodiscard]] virtual bool isServer() const noexcept = 0;
        [[nodiscard]] virtual i32 myPlayer() const noexcept = 0;  // 0 = the one at the server

        // False: another program decides what this entity does, its logic does not run here.
        [[nodiscard]] virtual bool runsHere(ecs::EntityId e) const = 0;
        // True: it has been sent to the server, or nobody here listens; do not deliver it.
        virtual bool passOn(const entity::Message& message) = 0;
        // Before a native of a script runs. `speaker`: whose script it is; `about`: the entity it is about. False: it is not for this screen.
        virtual bool called(u32 native, ecs::EntityId speaker, ecs::EntityId about, std::span<const script::Value> args) = 0;
        virtual void returned() = 0;                          // after it
        virtual void changed(ecs::EntityId e) = 0;            // a script writes a field of a component
        [[nodiscard]] virtual bool maySpawn(u64 classId) const = 0;  // only the server makes what everybody sees
        virtual void spawned(ecs::EntityId e, u64 classId) = 0;
        virtual void destroyed(ecs::EntityId e) = 0;          // on purpose, not because a part of the level is unloaded
    };
}
