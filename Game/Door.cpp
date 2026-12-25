// A door in C++ (T21.3): the same one as Content/Classes/Library/Door.achscript. The classes give it a part "Leaf".
#include <Acheron/Entity/GameModule.h>
#include <algorithm>

using namespace acheron;
using namespace acheron::entity;

class DoorLogic final : public EntityLogic
{
public:
    void prepare(EntityContext& ctx) override { m_interact = ctx.runtime.declareMessage("interact"); }

    void message(EntityContext&, const Message& m) override
    {
        if (m.type == m_interact) open = !open;
    }

    void update(EntityContext& ctx, f32 dt) override
    {
        const f32 target = open ? openAngle : 0.0f, step = openAngle / (std::max)(seconds, 0.01f) * dt;
        if (angle == target) return;
        angle += std::clamp(target - angle, -step, step);
        const EntityId leaf = ctx.part("Leaf");
        if (ctx.scene.isValid(leaf)) ctx.scene.transform(leaf).rotation = Quat::fromEulerDegrees({ 0.0f, angle, 0.0f });
    }

    f32 openAngle{ 90.0f }, seconds{ 0.8f };  // properties
    bool open{ false };                       // state
    f32 angle{ 0.0f };

private:
    MessageType m_interact{ 0 };
};

ACHERON_LOGIC(DoorLogic, "Door",
    .field("openAngle", &DoorLogic::openAngle, "Open Angle").range(0.0f, 180.0f).tooltip("How far it opens, in degrees")
    .field("seconds", &DoorLogic::seconds, "Seconds").range(0.05f, 10.0f).tooltip("How long it takes to open")
    .field("open", &DoorLogic::open).hidden()
    .field("angle", &DoorLogic::angle).hidden())
