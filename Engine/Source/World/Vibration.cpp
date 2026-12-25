#include <Acheron/World/Vibration.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace acheron::world
{
    void vibrate(Scene& scene, const Vibration& v)
    {
        if (v.seconds <= 0.0f || (v.low <= 0.0f && v.high <= 0.0f)) return;
        std::vector<Vibration>& all = scene.vibrations();
        if (all.size() >= 64) all.erase(all.begin());
        Vibration k = v;
        k.low  = std::clamp(k.low, 0.0f, 1.0f);
        k.high = std::clamp(k.high, 0.0f, 1.0f);
        k.age  = 0.0f;
        all.push_back(k);
    }

    void stepVibrations(Scene& scene, f32 dt, std::span<const Hands> hands, std::span<Felt> out)
    {
        std::vector<Vibration>& all = scene.vibrations();
        const auto add = [](f32& to, f32 x) { to = 1.0f - (1.0f - to) * (1.0f - std::clamp(x, 0.0f, 1.0f)); };  // several are more than one, but never too much
        const usize count = (std::min)(hands.size(), out.size());
        for (usize i = 0; i < count; ++i) out[i] = {};
        for (const Vibration& v : all)
        {
            const f32 t = v.age / v.seconds, now = 1.0f - t * t;
            const bool ofOne = v.of != ecs::kNullEntity && std::ranges::any_of(hands, [&](const Hands& h) { return h.player == v.of; });
            for (usize i = 0; i < count; ++i)
            {
                if (ofOne && hands[i].player != v.of) continue;
                const f32 near1 = v.radius > 0.0f ? 1.0f - static_cast<f32>((hands[i].at - v.at).length()) / v.radius : 1.0f;
                if (near1 <= 0.0f) continue;
                add(out[i].low, v.low * now * near1);
                add(out[i].high, v.high * now * near1);
            }
        }
        scene.registry().each<CameraShakeComponent>([&](ecs::EntityId, const CameraShakeComponent& c) {
            if (!c.enabled || c.trauma <= 0.0f || c.vibration <= 0.0f) return;
            const f32 k = c.trauma * c.trauma * c.vibration;
            for (usize i = 0; i < count; ++i) { add(out[i].low, k); add(out[i].high, k * 0.4f); } });
        for (Vibration& v : all) v.age += (std::max)(dt, 0.0f);
        std::erase_if(all, [](const Vibration& v) { return v.age >= v.seconds; });
    }

    std::string checkVibration()
    {
        Scene scene;
        const ecs::EntityId one = scene.createEntity("One"), two = scene.createEntity("Two"), door = scene.createEntity("Door");
        const Hands hands[2]{ { one, { 0, 0, 0 } }, { two, { 1.0e6, 0, 0 } } };
        Felt f[2];
        vibrate(scene, { .low = 0.8f, .high = 0.4f, .seconds = 0.5f, .radius = 20.0f, .at = { 5, 0, 0 } });
        stepVibrations(scene, 0.25f, hands, f);
        if (std::abs(f[0].low - 0.6f) > 1e-3f || std::abs(f[0].high - 0.3f) > 1e-3f || f[1].low != 0.0f) return std::format("a blow 5 of 20 m away is felt with {:.2f} and {:.2f}, far away with {:.2f}", f[0].low, f[0].high, f[1].low);
        stepVibrations(scene, 0.25f, hands, f);
        if (std::abs(f[0].low - 0.45f) > 1e-3f) return std::format("half way it is {:.2f}, not 0.45", f[0].low);
        stepVibrations(scene, 0.0f, hands, f);
        if (f[0].low != 0.0f || !scene.vibrations().empty()) return "it does not end";
        vibrate(scene, { .low = 0.5f, .of = two });
        vibrate(scene, { .low = 0.5f, .of = two });
        vibrate(scene, { .high = 0.3f, .of = door });  // a door is nobody: everybody
        stepVibrations(scene, 1.0f, hands, f);
        if (f[0].low != 0.0f || std::abs(f[1].low - 0.75f) > 1e-3f || std::abs(f[0].high - 0.3f) > 1e-3f) return std::format("for one player: {:.2f} and {:.2f}", f[0].low, f[1].low);
        CameraShakeComponent& c = scene.registry().emplace<CameraShakeComponent>(one);
        c.trauma = 1.0f; c.vibration = 0.7f;
        stepVibrations(scene, 0.0f, hands, f);
        if (std::abs(f[0].low - 0.7f) > 1e-3f || std::abs(f[1].low - 0.7f) > 1e-3f) return "a shaking camera is not felt";
        return {};
    }
}
