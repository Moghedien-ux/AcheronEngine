#pragma once
// T26.2: looks by place, by hour and by the story. A Look Zone changes values of the Environment for whoever looks from inside it, one
// per line: "gradeSaturation * 0.8", "exposure + 0.5", "fogAlbedo = (0.8, 0.9, 1)", "clouds = false", "sunIntensity * 0.5". The names
// are those of the scene files, or as the inspector shows them. Zones lie in each other: the one with the higher priority is on top.
#include <Acheron/World/Components.h>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace acheron::world
{
    class Scene;

    // What a zone can change besides the Environment: the sun, for this view only.
    struct LookSun
    {
        f32 sunIntensity{ 1.0f };
        Vec3 sunTint{ 1.0f, 1.0f, 1.0f };
    };

    struct LookField
    {
        const reflect::FieldInfo* info{ nullptr };
        bool sun{ false };       // of LookSun, not of the Environment
        bool weathers{ false };  // the weather sets it too: zones come after it
    };
    // All that can be changed, in the order of the inspector.
    [[nodiscard]] const std::vector<LookField>& lookFields();

    struct LookChange
    {
        enum class How : u8 { Set, Add, Times };
        const LookField* field{ nullptr };
        How how{ How::Set };
        Vec3 value{};  // x alone of a number, 0 or 1 of a switch, the place in the list of a choice
    };
    [[nodiscard]] std::optional<LookChange> readLookChange(std::string_view line, std::string& error);
    [[nodiscard]] std::string writeLookChange(const LookChange& c);

    // How far inside a zone a place is (m), 0 or less outside. A box counts to its sides only: who stands on its floor is not at its rim.
    [[nodiscard]] f32 zoneDepth(ZoneShape shape, const Vec3& size, f32 radius, const Mat4& world, const Vec3& place) noexcept;
    // 1 between two hours of the day, falling to 0 over `fade` hours before and after. From 22 to 5 goes over midnight; from 0 to 24 is always.
    [[nodiscard]] f32 hourWeight(f32 from, f32 to, f32 fade, f32 hour) noexcept;

    // The zones of one view.
    class LookZones
    {
    public:
        // While nothing is played, `when` only counts for the selected zone (entity index + 1).
        void update(Scene& scene, const Vec3& eye, f32 hour, f32 dt, bool atOnce, bool playing = true, u32 selected = 0);
        // The values that the weather sets too are applied after it, all others before.
        void apply(EnvironmentComponent& env, LookSun& sun, bool weathers);
        [[nodiscard]] u64 weather() const noexcept { return m_weather; }  // the kind of the topmost zone that has one, or 0
        [[nodiscard]] f32 weatherSeconds() const noexcept { return m_weatherSeconds; }
        [[nodiscard]] u32 active() const noexcept { return static_cast<u32>(m_now.size()); }

    private:
        struct Now
        {
            ecs::EntityId entity{};
            const LookZoneComponent* zone{ nullptr };
            i32 priority{ 0 };
            f32 target{ 0.0f }, shown{ 0.0f };
        };
        std::vector<Now> m_now;
        std::unordered_map<std::string, std::optional<LookChange>> m_read;
        u64 m_weather{ 0 };
        f32 m_weatherSeconds{ 0.0f };
    };

    [[nodiscard]] std::string checkLookZones();  // self-test: empty = passed
}
