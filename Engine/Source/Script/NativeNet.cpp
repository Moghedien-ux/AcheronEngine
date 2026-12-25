// What the calls of scripts mean to the other computers of a game (T25.8). Docs/Gameplay/Phase25.md, section T25.8.
#include <Acheron/Script/ScriptLogic.h>
#include "ScriptNatives.h"
#include "ScriptVm.h"
#include <Acheron/Core/Logger.h>
#include <algorithm>

namespace acheron::script
{
    namespace
    {
        constexpr std::string_view kSeen[] = { "addCameraShake", "emitBurst", "emitBurstAt", "hitStop", "jolt", "playEffect", "playSound", "playSoundAt", "pushBody", "restartEffect", "setAnimTrigger", "subtitle", "vibrate" };
        constexpr std::string_view kKept[] = { "fallDown", "mixSnapshot", "playCutscene", "playMusic", "setDynamicBoneStrength", "setDynamicBoneWind", "setEffectValue", "setMorph", "setMusic", "setSoundValue", "standUp", "stopCutscene", "stopMusic" };
        constexpr std::string_view kScreen[] = { "hideUi", "lockCamera", "playUi", "setUiList", "setUiValue", "showUi" };
        static_assert(std::is_sorted(std::begin(kSeen), std::end(kSeen)) && std::is_sorted(std::begin(kKept), std::end(kKept)) && std::is_sorted(std::begin(kScreen), std::end(kScreen)));

        const std::vector<NetKind>& kinds()
        {
            static const std::vector<NetKind> all = [] {
                std::vector<NetKind> out;
                const auto in = [](const auto& list, std::string_view name) { return std::binary_search(std::begin(list), std::end(list), name); };
                for (const Native& n : natives())
                    out.push_back(in(kSeen, n.name) ? NetKind::Seen : in(kKept, n.name) ? NetKind::Kept : in(kScreen, n.name) ? NetKind::Screen
                        : isAction(n.name) && (n.entity || n.help.find("(entity") != std::string_view::npos) ? NetKind::Changes : NetKind::None);
                return out;
            }();
            return all;
        }
    }

    NetKind netKind(u32 native) { return native < kinds().size() ? kinds()[native] : NetKind::None; }

    bool onlyServer(u32 native)
    {
        constexpr std::string_view kServer[] = { "loadGame", "loadLevel", "restartLevel", "saveGame", "setTimeScale" };
        return native < natives().size() && std::find(std::begin(kServer), std::end(kServer), natives()[native].name) != std::end(kServer);
    }

    u64 nativesHash()
    {
        static const u64 hash = [] {
            u64 h = 14695981039346656037ull;
            for (const Native& n : natives()) for (const char c : n.name) h = (h ^ static_cast<u8>(c)) * 1099511628211ull;
            return h ^ natives().size();
        }();
        return hash;
    }

    bool runNative(entity::EntityRuntime& runtime, world::Scene& scene, content::AssetDatabase& assets, u32 native, ecs::EntityId self, std::vector<Value> args)
    {
        if (native >= natives().size()) return false;
        const Native& n = natives()[native];
        if (args.size() < n.minArgs || args.size() > n.maxArgs || (n.entity && !scene.isValid(self))) return false;
        static const std::shared_ptr<const Program> nothing = std::make_shared<Program>();
        ScriptInstance instance(nothing, self);
        ScriptHost host{ &scene, &assets, runtime.audio, nullptr, &runtime, runtime.time(), nullptr, runtime.cameraForward };
        NativeCall c{ host, instance, self, args, {}, {} };
        n.run(c);
        if (!c.error.empty()) ACH_LOG_WARN("Net", "{}() of the server does not work here: {}", n.name, c.error);
        return c.error.empty();
    }
}
