// T26.7: see Face.h.
//  - What a face can do follows the Facial Action Coding System (Ekman & Friesen, 1978); the moods are its prototypes of the six basic emotions.
//  - Jaw and lips are moved apart from each other: Edwards, Landreth, Fiume, Singh, "JALI: An Animator-Centric Viseme Model for Expressive Lip
//    Synchronization", SIGGRAPH 2016.
//  - Eyes jump, rest and come before the head; blinks go with large jumps: Lee, Badler, Badler, "Eyes Alive", SIGGRAPH 2002.
#include <Acheron/Anim/Face.h>
#include <Acheron/Audio/Clip.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Morph.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <unordered_map>

namespace acheron::anim
{
    using namespace content;
    using world::FaceComponent;
    using world::Scene;
    using world::SkinnedMeshComponent;
    using world::TransformComponent;
    using enum FaceMove;

    namespace
    {
        std::atomic<bool> g_enabled{ true };
        FaceStats g_stats;
        constexpr f32 kDeg = 3.14159265f / 180.0f, kTurn = 6.28318531f;
        constexpr f32 kLook = 30.0f * kDeg;  // a look move of 1

        constexpr std::string_view kNames[kFaceMoves] = {
            "jawOpen", "mouthWide", "mouthRound", "lipsPress", "lipIn", "upperLipUp", "lowerLipDown", "smileL", "smileR", "frownL", "frownR", "sneerL", "sneerR", "cheekUpL", "cheekUpR", "tongueUp",
            "blinkL", "blinkR", "eyeWideL", "eyeWideR", "squintL", "squintR", "browInnerUp", "browOuterUpL", "browOuterUpR", "browDownL", "browDownR",
            "lookLeft", "lookRight", "lookUp", "lookDown", "happy", "sad", "angry", "afraid", "surprised", "disgusted" };

        // Shapes by the names that tools and scanners give them, in small letters without anything between them.
        struct Known { std::string_view name; FaceMove move; f32 weight; FaceMove also{ Count }; f32 alsoWeight{ 0.0f }; };
        constexpr Known kShapes[] = {
            // the 52 of face tracking on phones, which many characters have
            { "jawopen", JawOpen, 1 }, { "mouthopen", JawOpen, 1 }, { "mouthfunnel", MouthRound, 0.45f }, { "mouthpucker", MouthRound, 0.75f }, { "mouthstretchleft", MouthWide, 0.6f },
            { "mouthstretchright", MouthWide, 0.6f }, { "mouthpressleft", LipsPress, 0.7f }, { "mouthpressright", LipsPress, 0.7f }, { "mouthrolllower", LipIn, 0.6f, LipsPress, 0.15f },
            { "mouthrollupper", LipsPress, 0.15f }, { "mouthupperupleft", UpperLipUp, 1 }, { "mouthupperupright", UpperLipUp, 1 }, { "mouthlowerdownleft", LowerLipDown, 1 },
            { "mouthlowerdownright", LowerLipDown, 1 }, { "mouthsmileleft", SmileL, 1 }, { "mouthsmileright", SmileR, 1 }, { "mouthfrownleft", FrownL, 1 }, { "mouthfrownright", FrownR, 1 },
            { "nosesneerleft", SneerL, 1 }, { "nosesneerright", SneerR, 1 }, { "cheeksquintleft", CheekUpL, 1 }, { "cheeksquintright", CheekUpR, 1 }, { "eyeblinkleft", BlinkL, 1 },
            { "eyeblinkright", BlinkR, 1 }, { "eyewideleft", EyeWideL, 1 }, { "eyewideright", EyeWideR, 1 }, { "eyesquintleft", SquintL, 1 }, { "eyesquintright", SquintR, 1 },
            { "browinnerup", BrowInnerUp, 1 }, { "browouterupleft", BrowOuterUpL, 1 }, { "browouterupright", BrowOuterUpR, 1 }, { "browdownleft", BrowDownL, 1 }, { "browdownright", BrowDownR, 1 },
            { "eyelookupleft", LookUp, 1 }, { "eyelookupright", LookUp, 1 }, { "eyelookdownleft", LookDown, 1 }, { "eyelookdownright", LookDown, 1 }, { "eyelookinleft", LookRight, 1 },
            { "eyelookinright", LookLeft, 1 }, { "eyelookoutleft", LookLeft, 1 }, { "eyelookoutright", LookRight, 1 }, { "tongueup", TongueUp, 1 },
            // one shape for a sound
            { "visemepp", LipsPress, 1 }, { "visemeff", LipIn, 1 }, { "visemess", LowerLipDown, 0.9f }, { "visemeaa", JawOpen, 1 }, { "visemee", MouthWide, 0.35f, JawOpen, 0.2f },
            { "visemei", MouthWide, 0.7f }, { "visemeih", MouthWide, 0.7f }, { "visemeo", MouthRound, 0.3f, JawOpen, 0.2f }, { "visemeoh", MouthRound, 0.3f, JawOpen, 0.2f }, { "visemeu", MouthRound, 0.8f },
            { "visemeou", MouthRound, 0.8f }, { "aa", JawOpen, 1 }, { "ih", MouthWide, 0.7f }, { "ou", MouthRound, 0.8f }, { "ee", MouthWide, 0.35f }, { "oh", MouthRound, 0.3f },
            { "a", JawOpen, 1 }, { "i", MouthWide, 0.7f }, { "u", MouthRound, 0.8f }, { "e", MouthWide, 0.35f }, { "o", MouthRound, 0.3f },
            // plain words
            { "smile", SmileL, 0.5f, SmileR, 0.5f }, { "smilel", SmileL, 1 }, { "smiler", SmileR, 1 }, { "smileleft", SmileL, 1 }, { "smileright", SmileR, 1 }, { "frown", FrownL, 0.5f, FrownR, 0.5f },
            { "blink", BlinkL, 0.5f, BlinkR, 0.5f }, { "blinkl", BlinkL, 1 }, { "blinkr", BlinkR, 1 }, { "blinkleft", BlinkL, 1 }, { "blinkright", BlinkR, 1 }, { "eyesclosed", BlinkL, 0.5f, BlinkR, 0.5f },
            { "browup", BrowInnerUp, 1 }, { "browsup", BrowInnerUp, 1 }, { "browdown", BrowDownL, 0.5f, BrowDownR, 0.5f }, { "browsdown", BrowDownL, 0.5f, BrowDownR, 0.5f },
            { "happy", Happy, 1 }, { "joy", Happy, 1 }, { "sad", Sad, 1 }, { "sorrow", Sad, 1 }, { "angry", Angry, 1 }, { "anger", Angry, 1 }, { "afraid", Afraid, 1 }, { "fear", Afraid, 1 },
            { "surprised", Surprised, 1 }, { "surprise", Surprised, 1 }, { "disgusted", Disgusted, 1 }, { "disgust", Disgusted, 1 },
        };

        std::string plain(std::string_view s)  // small letters and digits
        {
            std::string out;
            for (const char c : s) if (std::isalnum(static_cast<unsigned char>(c))) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        }
        FaceMove moveOf(std::string_view name)
        {
            const std::string p = plain(name);
            for (usize i = 0; i < kFaceMoves; ++i) if (plain(kNames[i]) == p) return static_cast<FaceMove>(i);
            return Count;
        }
        // use(move, name, weight) for each entry of "jawOpen = Mouth_A 0.8; ..."
        template <typename F> void eachName(std::string_view text, F&& use)
        {
            const auto trim = [](std::string_view s) { while (!s.empty() && s.front() == ' ') s.remove_prefix(1); while (!s.empty() && s.back() == ' ') s.remove_suffix(1); return s; };
            while (!text.empty())
            {
                const usize end = text.find(';');
                const std::string_view entry = text.substr(0, end);
                text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
                const usize is = entry.find('=');
                if (is == std::string_view::npos) continue;
                if (const FaceMove m = moveOf(entry.substr(0, is)); m != Count) use(m, trim(entry.substr(is + 1)));
            }
        }

        Quat turnOf(const Mat4& m)
        {
            const Vec3 x = m.transformVector({ 1, 0, 0 }).normalized();
            Vec3 y = m.transformVector({ 0, 1, 0 });
            y = (y - x * Vec3::dot(x, y)).normalized();
            const Vec3 z = Vec3::cross(x, y);
            // from the axes, as rows
            const f32 t = x.x + y.y + z.z;
            Quat q;
            if (t > 0.0f) { const f32 s = std::sqrt(t + 1.0f) * 2.0f; q = { (y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, s * 0.25f }; }
            else if (x.x > y.y && x.x > z.z) { const f32 s = std::sqrt(1.0f + x.x - y.y - z.z) * 2.0f; q = { s * 0.25f, (x.y + y.x) / s, (z.x + x.z) / s, (y.z - z.y) / s }; }
            else if (y.y > z.z) { const f32 s = std::sqrt(1.0f + y.y - x.x - z.z) * 2.0f; q = { (x.y + y.x) / s, s * 0.25f, (y.z + z.y) / s, (z.x - x.z) / s }; }
            else { const f32 s = std::sqrt(1.0f + z.z - x.x - y.y) * 2.0f; q = { (z.x + x.z) / s, (y.z + z.y) / s, s * 0.25f, (x.y - y.x) / s }; }
            return q.normalized();
        }

        f32 random(FaceState& s) { s.chance = s.chance * 1664525u + 1013904223u; return static_cast<f32>(s.chance >> 8) / 16777216.0f; }
        f32 ease(f32 value, f32 want, f32 dt, f32 seconds) { return want + (value - want) * std::exp(-dt / seconds); }

        // Voices that were read already. Each one is read once, by a job, when somebody says it for the first time.
        struct Voices
        {
            struct Entry { std::shared_ptr<const audio::VoiceShapes> shapes; std::future<std::shared_ptr<const audio::VoiceShapes>> coming; const void* of{ nullptr }; };
            std::unordered_map<u64, Entry> all;
        };
        Voices& voices() { static Voices v; return v; }
        std::atomic<f64> g_voiceMs{ 0.0 };
        std::atomic<u32> g_voicesRead{ 0 };

        std::shared_ptr<const audio::VoiceShapes> readClip(const AudioClipAsset& c)
        {
            const auto t0 = std::chrono::steady_clock::now();
            std::shared_ptr<const std::vector<i16>> pcm = c.pcm16;
            if (!pcm && c.stream)
            {
                auto all = std::make_shared<std::vector<i16>>();
                const audio::StreamSource& s = *c.stream;
                const u64 blocks = (std::min)((s.frames + audio::kPackFrames - 1) / audio::kPackFrames, u64{ 600 } * c.sampleRate / audio::kPackFrames);  // ten minutes at most
                std::vector<u8> packed(static_cast<usize>(blocks) * audio::kPackBytes * s.channels);
                std::ifstream f(s.file, std::ios::binary);
                f.seekg(static_cast<std::streamoff>(s.offset));
                if (!f.read(reinterpret_cast<char*>(packed.data()), static_cast<std::streamsize>(packed.size()))) return std::make_shared<audio::VoiceShapes>();
                all->resize(static_cast<usize>(blocks) * audio::kPackFrames * s.channels);
                for (u64 b = 0; b < blocks; ++b)
                    audio::unpackBlock(packed.data() + b * audio::kPackBytes * s.channels, s.channels, all->data() + b * audio::kPackFrames * s.channels);
                pcm = std::move(all);
            }
            auto out = std::make_shared<audio::VoiceShapes>();
            if (pcm) *out = audio::readVoice(pcm->data(), pcm->size() / c.channels, c.channels, c.sampleRate);
            g_voiceMs.fetch_add(std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count());
            g_voicesRead.fetch_add(1);
            return out;
        }

        // Null while it is on its way.
        std::shared_ptr<const audio::VoiceShapes> voiceOf(const AssetDatabase& assets, u64 clip, JobSystem* jobs)
        {
            const AudioClipAsset* c = assets.audioClip(clip);
            if (!c) return std::make_shared<audio::VoiceShapes>();
            Voices& v = voices();
            const void* of = c->pcm16 ? static_cast<const void*>(c->pcm16.get()) : c->stream.get();
            Voices::Entry& e = v.all[clip];
            if (e.of != of && !e.coming.valid())
            {
                e.of = of;
                e.shapes = nullptr;
                if (jobs) e.coming = jobs->enqueue([c = *c] { return readClip(c); });
                else e.shapes = readClip(*c);
            }
            if (e.coming.valid() && e.coming.wait_for(std::chrono::seconds(0)) == std::future_status::ready) e.shapes = e.coming.get();
            return e.shapes;
        }
    }

    void setFacesEnabled(bool enabled) noexcept { g_enabled.store(enabled, std::memory_order_relaxed); }
    bool facesEnabled() noexcept { return g_enabled.load(std::memory_order_relaxed); }
    const FaceStats& faceStats() noexcept { return g_stats; }
    std::string_view nameOf(FaceMove move) noexcept { return move < Count ? kNames[static_cast<usize>(move)] : std::string_view{}; }

    FaceMoves mood(u32 kind) noexcept
    {
        FaceMoves m{};
        struct Part { FaceMove move; f32 weight; };
        const auto set = [&](std::initializer_list<Part> list) { for (const auto& [k, v] : list) m[static_cast<usize>(k)] = v; };
        switch (kind)
        {
        case 1: set({ { SmileL, 0.75f }, { SmileR, 0.75f }, { CheekUpL, 0.7f }, { CheekUpR, 0.7f }, { SquintL, 0.3f }, { SquintR, 0.3f }, { UpperLipUp, 0.2f }, { Happy, 1 } }); break;
        case 2: set({ { FrownL, 0.7f }, { FrownR, 0.7f }, { BrowInnerUp, 0.85f }, { BrowDownL, 0.25f }, { BrowDownR, 0.25f }, { LookDown, 0.2f }, { BlinkL, 0.12f }, { BlinkR, 0.12f }, { Sad, 1 } }); break;
        case 3: set({ { BrowDownL, 1 }, { BrowDownR, 1 }, { EyeWideL, 0.35f }, { EyeWideR, 0.35f }, { SquintL, 0.45f }, { SquintR, 0.45f }, { LipsPress, 0.55f }, { SneerL, 0.35f }, { SneerR, 0.35f }, { FrownL, 0.25f }, { FrownR, 0.25f }, { Angry, 1 } }); break;
        case 4: set({ { BrowInnerUp, 1 }, { BrowOuterUpL, 0.5f }, { BrowOuterUpR, 0.5f }, { BrowDownL, 0.3f }, { BrowDownR, 0.3f }, { EyeWideL, 0.9f }, { EyeWideR, 0.9f }, { MouthWide, 0.5f }, { JawOpen, 0.15f }, { Afraid, 1 } }); break;
        case 5: set({ { BrowInnerUp, 1 }, { BrowOuterUpL, 1 }, { BrowOuterUpR, 1 }, { EyeWideL, 0.75f }, { EyeWideR, 0.75f }, { JawOpen, 0.4f }, { Surprised, 1 } }); break;
        case 6: set({ { SneerL, 1 }, { SneerR, 1 }, { UpperLipUp, 0.6f }, { FrownL, 0.4f }, { FrownR, 0.4f }, { BrowDownL, 0.5f }, { BrowDownR, 0.5f }, { SquintL, 0.4f }, { SquintR, 0.4f }, { Disgusted, 1 } }); break;
        default: break;
        }
        return m;
    }

    FaceRig findFace(const SkeletonAsset& skel, std::string_view names)
    {
        FaceRig rig;
        const usize n = skel.bones.size();
        if (n == 0) return rig;
        std::vector<Vec3> at(n);
        std::vector<Quat> turn(n);
        std::vector<u32> depth(n, 0);
        std::vector<std::string> low(n), last(n);
        f32 floor = 1e9f, top = -1e9f;
        for (usize i = 0; i < n; ++i)
        {
            const Mat4 rest = skel.bones[i].inverseBindMatrix.inverse();
            at[i]   = rest.getTranslation();
            turn[i] = turnOf(rest);
            if (skel.bones[i].parentIndex >= 0) depth[i] = depth[static_cast<usize>(skel.bones[i].parentIndex)] + 1;
            const std::string& name = skel.bones[i].name;
            low[i]  = plain(name);
            const usize cut = name.find_last_of(" :|");  // "Bip01 LEye"
            last[i] = cut == std::string::npos ? name : name.substr(cut + 1);
            floor = (std::min)(floor, at[i].y); top = (std::max)(top, at[i].y);
        }
        const auto has = [&](usize i, std::initializer_list<std::string_view> words) { for (const std::string_view w : words) if (low[i].find(w) != std::string::npos) return true; return false; };
        const auto shallowest = [&](auto&& fits) { i32 found = -1; for (usize i = 0; i < n; ++i) if (fits(i) && (found < 0 || depth[i] < depth[static_cast<usize>(found)])) found = static_cast<i32>(i); return found; };
        rig.head = shallowest([&](usize i) { return has(i, { "head" }) && !has(i, { "headtop", "headend", "headnub", "forehead" }); });
        if (rig.head < 0) return rig;
        const usize head = static_cast<usize>(rig.head);
        for (i32 p = skel.bones[head].parentIndex; p >= 0; p = skel.bones[static_cast<usize>(p)].parentIndex) if (has(static_cast<usize>(p), { "neck" })) rig.neck = p;  // the lowest
        std::vector<u8> inside(n, 0);
        inside[head] = 1;
        for (usize i = 0; i < n; ++i) if (const i32 p = skel.bones[i].parentIndex; p >= 0 && inside[static_cast<usize>(p)]) inside[i] = 1;

        // the eyes: they say how large the face is
        const auto isEye = [&](usize i) { return inside[i] && has(i, { "eye" }) && !has(i, { "brow", "lid", "blink", "lash", "end", "nub", "target", "socket" }); };
        {   // Where it points: from the head to what is in its face.
            Vec3 front{};
            for (usize i = 0; i < n; ++i) if (inside[i] && (isEye(i) || has(i, { "nose", "lip", "mouth", "brow" }))) front = front + (at[i] - at[head]);
            if (std::hypot(front.x, front.z) > 1e-5f) rig.ahead = std::abs(front.x) > std::abs(front.z) ? Vec3{ front.x < 0.0f ? -1.0f : 1.0f, 0, 0 } : Vec3{ 0, 0, front.z < 0.0f ? -1.0f : 1.0f };
        }
        const Vec3 aside{ rig.ahead.z, 0.0f, -rig.ahead.x };  // +x for a face that points along +z
        const auto off = [&](usize i) { return Vec3::dot(at[i] - at[head], aside); };
        i32 eyes[2] = { -1, -1 };  // on either side
        for (usize i = 0; i < n; ++i)
            if (isEye(i))
                if (i32& e = eyes[off(i) < 0.0f ? 1 : 0]; e < 0 || depth[i] < depth[static_cast<usize>(e)]) e = static_cast<i32>(i);
        for (const i32 e : eyes) if (e >= 0) rig.eyes.push_back(e);
        rig.unit = eyes[0] >= 0 && eyes[1] >= 0 ? (at[static_cast<usize>(eyes[0])] - at[static_cast<usize>(eyes[1])]).length() : (top - floor) * 0.037f;
        rig.unit = std::clamp(rig.unit, 1e-4f, 100.0f);
        if (rig.neck >= 0) rig.rest.emplace_back(rig.neck, turn[static_cast<usize>(rig.neck)]);
        rig.rest.emplace_back(rig.head, turn[head]);
        for (const i32 e : rig.eyes) rig.rest.emplace_back(e, turn[static_cast<usize>(e)]);

        // Which side is the character's left: the one its left eye or lid is on.
        f32 left = 0.0f;
        const auto side = [&](usize i) {  // 1 left, -1 right, 0 the name does not say
            const std::string& s = last[i];
            const std::string p = plain(s);
            if (p.starts_with("left") || p.ends_with("left")) return 1;
            if (p.starts_with("right") || p.ends_with("right")) return -1;
            if (s.size() > 1 && (s[0] == 'L' || s[0] == 'R') && std::isupper(static_cast<unsigned char>(s[1]))) return s[0] == 'L' ? 1 : -1;
            for (usize k = 0; k < s.size(); ++k)
            {
                const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[k])));
                const bool a = k == 0 || s[k - 1] == '_' || s[k - 1] == '.' || s[k - 1] == '-', b = k + 1 == s.size() || s[k + 1] == '_' || s[k + 1] == '.' || s[k + 1] == '-';
                if (a && b && (c == 'l' || c == 'r')) return c == 'l' ? 1 : -1;
            }
            if (s.size() > 1 && std::islower(static_cast<unsigned char>(s[s.size() - 2])) && (s.back() == 'L' || s.back() == 'R')) return s.back() == 'L' ? 1 : -1;  // "EyeL"
            return 0;
        };
        for (usize i = 0; i < n; ++i) if (inside[i]) left += static_cast<f32>(side(i)) * off(i);
        const f32 leftX = left < 0.0f ? -1.0f : 1.0f;

        const f32 u = rig.unit;
        const auto shift = [&](usize i, FaceMove m, Vec3 by) {  // `by`: x outwards, y up, z ahead, in distances of the eyes
            const f32 out = off(i) < 0.0f ? -1.0f : 1.0f;
            const Quat above = skel.bones[i].parentIndex >= 0 ? turn[static_cast<usize>(skel.bones[i].parentIndex)] : Quat::identity();
            rig.parts.push_back({ static_cast<i32>(i), m, above.conjugate().rotate((aside * (by.x * out) + Vec3{ 0, by.y, 0 } + rig.ahead * by.z) * u), {}, 0.0f, {} });
        };
        // Nods by `degrees` (down) around the place `about`.
        const auto nod = [&](usize i, FaceMove m, f32 degrees, const Vec3& about) {
            const f32 sign = Quat::fromAxisAngle(aside, 0.1f).rotate(rig.ahead).y < 0.0f ? 1.0f : -1.0f;
            const Quat above = skel.bones[i].parentIndex >= 0 ? turn[static_cast<usize>(skel.bones[i].parentIndex)] : Quat::identity();
            rig.parts.push_back({ static_cast<i32>(i), m, {}, above.conjugate().rotate(aside), sign * degrees * kDeg, above.conjugate().rotate(at[i] - about) });
        };
        std::vector<u8> named(n, 0);
        eachName(names, [&](FaceMove m, std::string_view bone) {
            // A bone by name does what the bones of its kind do: a jaw nods, a lid closes, the others are shifted.
            const i32 b = skel.findBone(bone);
            if (b < 0) return;
            const usize i = static_cast<usize>(b);
            named[i] = 1;
            switch (m)
            {
            case JawOpen: nod(i, m, 20.0f, at[i]); break;
            case BlinkL: case BlinkR: nod(i, m, 38.0f, at[i]); break;
            case SmileL: case SmileR: shift(i, m, { 0.10f, 0.16f, -0.05f }); break;
            case FrownL: case FrownR: shift(i, m, { 0.02f, -0.13f, 0 }); break;
            case BrowInnerUp: case BrowOuterUpL: case BrowOuterUpR: case UpperLipUp: case CheekUpL: case CheekUpR: case SneerL: case SneerR: shift(i, m, { 0, 0.11f, 0 }); break;
            case BrowDownL: case BrowDownR: case LowerLipDown: shift(i, m, { 0, -0.10f, 0 }); break;
            case MouthWide: shift(i, m, { 0.11f, 0.01f, -0.05f }); break;
            case MouthRound: shift(i, m, { -0.15f, 0, 0.11f }); break;
            default: break;
            }
        });

        const i32 jaw = shallowest([&](usize i) { return inside[i] && has(i, { "jaw", "chin" }) && !has(i, { "end", "nub" }); });
        for (usize i = 0; i < n; ++i)
        {
            if (!inside[i] || named[i] || static_cast<i32>(i) == rig.head || has(i, { "end", "nub" })) continue;
            const bool isLeft = off(i) * leftX > 0.0f, middle = std::abs(off(i)) < 0.05f * u;
            const FaceMove l = isLeft ? BlinkL : BlinkR;
            const auto of = [&](FaceMove forLeft) { return isLeft ? forLeft : static_cast<FaceMove>(static_cast<u8>(forLeft) + 1); };
            if (static_cast<i32>(i) == jaw) { nod(i, JawOpen, 20.0f, at[i]); continue; }
            if (has(i, { "brow" }))
            {
                const bool inner = middle || has(i, { "inner", "in", "mid" });
                if (inner) shift(i, BrowInnerUp, { -0.02f, 0.13f, 0 });
                if (inner && !middle) { shift(i, of(BrowOuterUpL), { 0, 0.04f, 0 }); }
                if (!inner) { shift(i, of(BrowOuterUpL), { 0, 0.13f, 0 }); shift(i, BrowInnerUp, { 0, 0.03f, 0 }); }
                if (middle) { shift(i, BrowDownL, { 0, -0.05f, 0 }); shift(i, BrowDownR, { 0, -0.05f, 0 }); }
                else shift(i, of(BrowDownL), { inner ? -0.05f : 0.0f, inner ? -0.11f : -0.05f, 0 });
                continue;
            }
            if (has(i, { "lid", "blink" }))
            {
                const i32 eye = eyes[off(i) < 0.0f ? 1 : 0];
                if (eye < 0) continue;
                const Vec3 c = at[static_cast<usize>(eye)], arm = at[i] - c;
                const bool lower = has(i, { "bottom", "lower", "low" }) || (!has(i, { "top", "upper", "up" }) && arm.y < 0.0f);
                // How far the lids are apart, seen from the middle of the eye.
                f32 other = 0.0f;
                bool found = false;
                for (usize k = 0; k < n; ++k)
                    if (k != i && inside[k] && has(k, { "lid", "blink" }) && (off(k) < 0.0f) == (off(i) < 0.0f) && (at[k].y - at[i].y) * (lower ? 1.0f : -1.0f) > 0.02f * u) { other = std::atan2(at[k].y - c.y, Vec3::dot(at[k] - c, rig.ahead)); found = true; }
                const f32 here = std::atan2(arm.y, Vec3::dot(arm, rig.ahead)), gap = std::clamp(found ? std::abs(here - other) / kDeg : 45.0f, 20.0f, 70.0f);
                if (lower) { nod(i, l, -0.12f * gap, c); nod(i, of(SquintL), -0.25f * gap, c); nod(i, LookDown, 5.0f, c); nod(i, LookUp, -3.0f, c); }
                else { nod(i, l, 0.90f * gap, c); nod(i, of(SquintL), 0.16f * gap, c); nod(i, of(EyeWideL), -0.22f * gap, c); nod(i, LookDown, 17.0f, c); nod(i, LookUp, -13.0f, c); }
                continue;
            }
            if (has(i, { "tongue" })) { nod(i, TongueUp, -14.0f, at[i]); continue; }
            if (has(i, { "cheek" })) { shift(i, of(CheekUpL), { 0.02f, 0.09f, 0.02f }); shift(i, of(SmileL), { 0.02f, 0.04f, 0.02f }); continue; }
            if (has(i, { "nose", "nostril" })) { shift(i, SneerL, { 0, middle ? 0.02f : 0.05f, 0 }); shift(i, SneerR, { 0, middle ? 0.02f : 0.05f, 0 }); continue; }
            const bool corner = has(i, { "corner" });
            if (corner || has(i, { "lip", "mouth" }))
            {
                const bool below = !corner && (has(i, { "lower", "bottom", "lowlip" }) || (!has(i, { "upper", "top" }) && jaw >= 0 && at[i].y < at[static_cast<usize>(jaw)].y));
                bool onJaw = false;
                for (i32 p = static_cast<i32>(i); p >= 0; p = skel.bones[static_cast<usize>(p)].parentIndex) onJaw |= p == jaw;
                if (corner)
                {
                    shift(i, of(SmileL), { 0.12f, 0.16f, -0.08f }); shift(i, of(FrownL), { 0.02f, -0.14f, -0.02f });
                    shift(i, MouthWide, { 0.13f, 0.01f, -0.07f }); shift(i, MouthRound, { -0.17f, 0, 0.09f });
                    if (!onJaw) shift(i, JawOpen, { -0.03f, -0.20f, -0.03f });
                    continue;
                }
                if (below)
                {
                    if (!onJaw) shift(i, JawOpen, { 0, -0.42f, -0.08f });
                    shift(i, LowerLipDown, { 0, -0.09f, 0 }); shift(i, LipsPress, { 0, 0.035f, -0.03f }); shift(i, LipIn, { 0, 0.10f, -0.08f }); shift(i, MouthRound, { middle ? 0.0f : -0.08f, 0.02f, 0.12f });
                }
                else { shift(i, UpperLipUp, { 0, 0.09f, 0 }); shift(i, LipsPress, { 0, -0.035f, -0.03f }); shift(i, MouthRound, { middle ? 0.0f : -0.08f, -0.02f, 0.12f }); }
                if (!middle)
                {
                    shift(i, MouthWide, { 0.06f, 0, -0.02f });
                    shift(i, of(SmileL), { 0.05f, 0.05f, -0.02f }); shift(i, of(FrownL), { 0, -0.04f, 0 });
                }
            }
        }
        return rig;
    }

    std::vector<FaceShape> findShapes(const MeshAsset& mesh, std::string_view names)
    {
        std::vector<FaceShape> out;
        const auto add = [&](const std::string& name, FaceMove m, f32 w) { out.push_back({ morphHash(name), name, m, w }); };
        std::vector<u8> named(mesh.morphs.size(), 0);
        eachName(names, [&](FaceMove m, std::string_view text) {
            f32 weight = 1.0f;
            for (usize i = 0; i < mesh.morphs.size(); ++i)
            {
                const std::string& s = mesh.morphs[i].name;
                if (!text.starts_with(s)) continue;
                if (text.size() > s.size()) { if (text[s.size()] != ' ') continue; weight = std::strtof(std::string(text.substr(s.size())).c_str(), nullptr); }
                add(s, m, weight);
                named[i] = 1;
                break;
            }
        });
        bool fine = false, smiles = false;  // it has the single moves; then what stands for a whole sound or mood is not used as well
        std::vector<const Known*> known(mesh.morphs.size(), nullptr);
        for (usize i = 0; i < mesh.morphs.size(); ++i)
        {
            const std::string& s = mesh.morphs[i].name;
            const std::string whole = plain(s), end = plain(std::string_view(s).substr(s.find_last_of(".:|") == std::string::npos ? 0 : s.find_last_of(".:|") + 1));  // "blendShape1.jawOpen"
            for (const Known& k : kShapes) if (k.name == whole || k.name == end) { known[i] = &k; break; }
            if (!known[i]) continue;
            fine   |= known[i]->name == "jawopen";
            smiles |= known[i]->move == SmileL;
        }
        for (usize i = 0; i < mesh.morphs.size(); ++i)
        {
            if (!known[i] || named[i]) continue;
            const Known& k = *known[i];
            if (fine && (k.name.starts_with("viseme") || k.name.size() <= 2)) continue;
            if (smiles && k.move >= Happy) continue;
            add(mesh.morphs[i].name, k.move, k.weight);
            if (k.also != Count) add(mesh.morphs[i].name, k.also, k.alsoWeight);
        }
        return out;
    }

    void applyFace(const SkeletonAsset& skel, const FaceRig& rig, const FaceState& state, f32 lively, bool looks, Pose& pose)
    {
        if (rig.head < 0 || pose.rotations.size() < skel.bones.size()) return;
        // ---- where head and eyes look ----
        const f32 share = looks ? state.share : 0.0f;
        const auto modelTurn = [&](i32 bone) {
            Quat q = Quat::identity();
            i32 chain[64];
            u32 n = 0;
            for (i32 b = bone; b >= 0 && n < 64; b = skel.bones[static_cast<usize>(b)].parentIndex) chain[n++] = b;
            while (n-- > 0) q = q * pose.rotations[static_cast<usize>(chain[n])];
            return q.normalized();
        };
        const auto restOf = [&](i32 bone) { for (const auto& [b, q] : rig.rest) if (b == bone) return q; return Quat::identity(); };
        const f32 front = std::atan2(rig.ahead.x, rig.ahead.z);
        const auto anglesOf = [&](const Vec3& d) { return std::pair{ std::remainder(std::atan2(d.x, d.z) - front, kTurn), std::asin(std::clamp(d.y, -1.0f, 1.0f)) }; };
        // Turns a bone by yaw and pitch, seen in the model.
        const auto turnBy = [&](i32 bone, f32 yaw, f32 pitch, f32 roll) {
            const Quat now = modelTurn(bone);
            const Vec3 is = (now * restOf(bone).conjugate()).rotate(rig.ahead);
            const Vec3 flat = Vec3{ is.z, 0.0f, -is.x };
            const Vec3 across = flat.lengthSq() > 1e-6f ? flat.normalized() : Vec3{ 1, 0, 0 };
            const Quat solved = (Quat::fromAxisAngle({ 0, 1, 0 }, yaw) * Quat::fromAxisAngle(across, -pitch) * Quat::fromAxisAngle(is.normalized(), roll) * now).normalized();
            const i32 parent = skel.bones[static_cast<usize>(bone)].parentIndex;
            const Quat above = parent >= 0 ? modelTurn(parent) : Quat::identity();
            pose.rotations[static_cast<usize>(bone)] = (above.conjugate() * solved).normalized();
        };
        const auto forward = [&](i32 bone) { return (modelTurn(bone) * restOf(bone).conjugate()).rotate(rig.ahead); };
        {
            const auto [yaw, pitch] = anglesOf(forward(rig.head));
            const f32 y = std::remainder(state.headYaw - yaw, kTurn) * share + state.sway.x * lively, p = (state.headPitch - pitch) * share + state.sway.y * lively;
            if (rig.neck >= 0)
            {
                turnBy(rig.neck, y * 0.35f, p * 0.35f, state.sway.z * lively * 0.4f);
                turnBy(rig.head, y * 0.65f, p * 0.65f, state.sway.z * lively * 0.6f);
            }
            else turnBy(rig.head, y, p, state.sway.z * lively);
        }
        f32 lidPitch = 0.0f;
        if (!rig.eyes.empty())
        {
            const auto [headYaw, headPitch] = anglesOf(forward(rig.head));
            // From straight ahead to the target; the glances come on top of both.
            f32 y = std::remainder(state.eyeYaw - headYaw, kTurn) * share + state.glanceYaw, p = (state.eyePitch - headPitch) * share + state.glancePitch;
            y = std::clamp(y, -33.0f * kDeg, 33.0f * kDeg);
            p = std::clamp(p, -24.0f * kDeg, 20.0f * kDeg);
            for (const i32 eye : rig.eyes) turnBy(eye, y, p, 0.0f);
            lidPitch = p / kLook;
        }
        // ---- the bones of the face ----
        for (const FaceRig::Part& part : rig.parts)
        {
            f32 w = state.moves[static_cast<usize>(part.move)];
            if (part.move == LookUp) w = (std::max)(lidPitch, 0.0f);
            else if (part.move == LookDown) w = (std::max)(-lidPitch, 0.0f);
            if (std::abs(w) < 1e-4f) continue;
            Vec3& at = pose.positions[static_cast<usize>(part.bone)];
            at = at + part.shift * w;
            if (part.angle != 0.0f)
            {
                const Quat q = Quat::fromAxisAngle(part.axis, part.angle * w);
                Quat& turn = pose.rotations[static_cast<usize>(part.bone)];
                at   = at + (q.rotate(part.arm) - part.arm);
                turn = (q * turn).normalized();
            }
        }
    }

    // ---- who speaks -----------------------------------------------------------------------------------------------------
    FaceComponent* faceOf(Scene& scene, ecs::EntityId e)
    {
        for (u32 k = 0; k < 16 && scene.isValid(e); ++k, e = scene.parentOf(e)) if (auto* f = scene.registry().tryGet<FaceComponent>(e)) return f;
        return nullptr;
    }
    namespace
    {
        // The face of an entity, of what it belongs to, or of what belongs to it.
        FaceComponent* faceAround(Scene& scene, ecs::EntityId e, u32 depth = 0)
        {
            if (!scene.isValid(e)) return nullptr;
            if (depth == 0) if (FaceComponent* f = faceOf(scene, e)) return f;
            if (auto* f = scene.registry().tryGet<FaceComponent>(e)) return f;
            if (depth < 4)
                if (const auto* h = scene.registry().tryGet<world::HierarchyComponent>(e))
                    for (const ecs::EntityId c : h->children) if (FaceComponent* f = faceAround(scene, c, depth + 1)) return f;
            return nullptr;
        }
        FaceState& stateOf(FaceComponent& f)
        {
            if (!f.state.ptr) f.state.ptr = std::make_shared<FaceState>();
            return *f.state.ptr;
        }
    }

    bool speak(Scene& scene, ecs::EntityId who, u64 clip, u64 playing, f32 seconds, f32 pitch, ecs::EntityId to)
    {
        FaceComponent* f = faceAround(scene, who);
        if (!f) return false;
        FaceState& s = stateOf(*f);
        s.voice = nullptr; s.clip = clip; s.playing = playing; s.at = 0.0f; s.length = seconds; s.pitch = (std::max)(pitch, 0.05f); s.speaking = true; s.to = to;
        return true;
    }
    bool speakText(Scene& scene, ecs::EntityId who, std::string_view text, ecs::EntityId to)
    {
        FaceComponent* f = faceAround(scene, who);
        if (!f) return false;
        FaceState& s = stateOf(*f);
        auto v = std::make_shared<audio::VoiceShapes>();
        if (f->withoutVoice) *v = audio::voiceOfText(text);
        s.length = f->withoutVoice ? v->seconds() : (std::max)(1.5f, static_cast<f32>(text.size()) / 15.0f);
        s.voice = std::move(v); s.clip = 0; s.playing = 0; s.at = 0.0f; s.pitch = 1.0f; s.speaking = true; s.to = to;
        return true;
    }
    void stopSpeaking(Scene& scene, u64 playing)
    {
        if (playing) scene.registry().each<FaceComponent>([&](ecs::EntityId, FaceComponent& f) { if (f.state.ptr && f.state.ptr->playing == playing) f.state.ptr->speaking = false; });
    }
    void silence(Scene& scene, ecs::EntityId who) { if (FaceComponent* f = faceAround(scene, who); f && f->state.ptr) f->state.ptr->speaking = false; }

    // ---- a frame ----------------------------------------------------------------------------------------------------------
    void updateSceneFaces(Scene& scene, const AssetDatabase& assets, f32 dt, bool playing, JobSystem* jobs, const DVec3* camera)
    {
        auto& reg = scene.registry();
        g_stats = {};
        g_stats.voicesRead = g_voicesRead.load();
        g_stats.voiceMs    = g_voiceMs.load();
        if (!facesEnabled() || !reg.any<FaceComponent>()) return;
        const auto t0 = std::chrono::steady_clock::now();

        struct Head { ecs::EntityId entity; DVec3 at; f32 loud; };
        std::vector<Head> speakers;
        std::vector<ecs::EntityId> needMorph;
        const auto headOf = [&](ecs::EntityId e) {  // of anybody
            if (const FaceComponent* f = reg.tryGet<FaceComponent>(e); f && f->state.ptr && f->state.ptr->placed) return f->state.ptr->headAt;
            const TransformComponent& t = reg.get<TransformComponent>(e);
            f32 up = 1.6f;
            if (const auto* c = reg.tryGet<world::CharacterControllerComponent>(e)) up = c->height * 0.92f;
            return t.worldPosition + DVec3{ 0, up, 0 };
        };

        // 1. What each one says, and where its head is.
        reg.each<FaceComponent>([&](ecs::EntityId e, FaceComponent& f) {
            ++g_stats.faces;
            FaceState& s = stateOf(f);
            if (s.chance == 0) { s.chance = static_cast<u32>(scene.uuid(e) * 2654435761u >> 7) | 1u; s.clock = random(s) * 100.0; s.nextBlink = random(s) * 4.0f; }
            const TransformComponent& t = reg.get<TransformComponent>(e);
            if (!s.placed) s.headAt = t.worldPosition + DVec3{ 0, 1.6, 0 };
            s.near_ = f.enabled && (!camera || (s.headAt - *camera).lengthSq() < f64{ f.distance } * f.distance);
            s.now = {};
            if (s.speaking)
            {
                if (!s.voice && s.clip) s.voice = voiceOf(assets, s.clip, jobs);
                if (s.voice) { s.now = s.voice->at(s.at); if (s.length <= 0.0f) s.length = s.voice->seconds() / s.pitch; }
                s.at += dt * s.pitch;
                if (s.length > 0.0f && s.at >= s.length * s.pitch + 0.05f) s.speaking = false;
            }
            if (s.speaking) { ++g_stats.speaking; speakers.push_back({ e, s.headAt, 1.0f }); }
        });

        // 2. The rest of the face.
        reg.each<FaceComponent>([&](ecs::EntityId e, FaceComponent& f) {
            FaceState& s = *f.state.ptr;
            if (!s.near_) { s.moves = {}; s.share = 0.0f; return; }
            ++g_stats.near_;
            s.clock += dt;
            const TransformComponent& t = reg.get<TransformComponent>(e);

            // ---- who it looks at ----
            ecs::EntityId target = scene.find(f.at);
            const bool told = scene.isValid(target);
            if (!told)
            {
                target = ecs::kNullEntity;
                if (f.looks && playing)
                {
                    f64 best = f64{ f.reach } * f.reach;
                    if (s.speaking)
                    {
                        if (scene.isValid(s.to) && s.to != e && (headOf(s.to) - s.headAt).lengthSq() < best) target = s.to;
                        else
                        {
                            // whoever is near, those it was speaking to first
                            const auto offer = [&](ecs::EntityId o) {
                                if (o == e) return;
                                const Vec3 way = t.world.inverse().transformVector((headOf(o) - s.headAt).toFloat());
                                const f64 d = static_cast<f64>(way.lengthSq()) * (o == s.seen ? 0.5 : 1.0);
                                if (d < best && std::abs(std::remainder(std::atan2(way.x, way.z) - std::atan2(s.ahead.x, s.ahead.z), kTurn)) < 1.6f) { best = d; target = o; }
                            };
                            reg.each<FaceComponent>([&](ecs::EntityId o, FaceComponent&) { offer(o); });
                            reg.each<world::CharacterControllerComponent>([&](ecs::EntityId o, world::CharacterControllerComponent&) { offer(o); });
                        }
                    }
                    else for (const Head& h : speakers) if (const f64 d = (h.at - s.headAt).lengthSq(); h.entity != e && d < best) { best = d; target = h.entity; }
                }
            }
            f32 yaw = 0.0f, pitch = 0.0f;
            bool look = scene.isValid(target);
            if (look)
            {
                const Vec3 way = t.world.inverse().transformVector((headOf(target) - s.headAt).toFloat());
                yaw   = std::remainder(std::atan2(way.x, way.z) - std::atan2(s.ahead.x, s.ahead.z), kTurn);
                pitch = std::atan2(way.y, std::sqrt(way.x * way.x + way.z * way.z));
                look  = way.lengthSq() > 1e-4f && std::abs(yaw) < (s.seen == target && s.share > 0.3f ? 1.95f : 1.7f);  // what is behind it is let go
            }
            const bool fresh = look && s.seen != target;
            if (look && s.share < 0.02f) { s.headYaw = s.headPitch = s.headYawSpeed = s.headPitchSpeed = 0.0f; s.eyeYaw = s.eyePitch = 0.0f; }
            if ((look ? target : ecs::kNullEntity) != s.seen) s.nextGlance = 0.0f;  // what it was looking about for is over
            s.seen  = look ? target : ecs::kNullEntity;
            s.share = ease(s.share, look ? 1.0f : 0.0f, dt, look ? 0.12f : 0.45f);
            if (s.share < 1e-3f) s.share = 0.0f;
            if (look)
            {
                // The eyes are there first, the head follows and does not go all the way.
                const f32 far_ = std::abs(yaw - s.eyeYaw) + std::abs(pitch - s.eyePitch);
                if (fresh && far_ > 0.4f && s.blink < 0.0f && random(s) < 0.7f) s.blink = 0.0f;
                const f32 most = 480.0f * kDeg * dt;
                s.eyeYaw   += std::clamp(yaw - s.eyeYaw, -most, most);
                s.eyePitch += std::clamp(pitch - s.eyePitch, -most, most);
                const f32 wantYaw = std::clamp(yaw * 0.85f, -68.0f * kDeg, 68.0f * kDeg), wantPitch = std::clamp(pitch * 0.75f, -32.0f * kDeg, 28.0f * kDeg);
                // a spring without swinging, in steps that are the same at any frame rate
                constexpr f32 kStiff = 9.0f;
                const auto pull = [&](f32& x, f32& v, f32 want) {
                    const f32 d = x - want, c = v + kStiff * d, k = std::exp(-kStiff * dt);
                    x = want + (d + c * dt) * k;
                    v = (v - kStiff * c * dt) * k;
                };
                pull(s.headYaw, s.headYawSpeed, wantYaw);
                pull(s.headPitch, s.headPitchSpeed, wantPitch);
            }

            // ---- glances ----
            s.nextGlance -= dt;
            if (s.nextGlance <= 0.0f)
            {
                const f32 a = (random(s) * 2.0f - 1.0f), b = (random(s) * 2.0f - 1.0f), away = random(s);
                if (look && !(s.speaking && away < 0.18f)) { s.wantYaw = a * 1.8f * kDeg; s.wantPitch = b * 1.8f * kDeg - 0.8f * kDeg; s.nextGlance = 0.35f + random(s) * 1.4f; }  // from eye to eye to mouth
                else if (look) { s.wantYaw = (a < 0.0f ? -1.0f : 1.0f) * (9.0f + 9.0f * std::abs(a)) * kDeg; s.wantPitch = b * 8.0f * kDeg; s.nextGlance = 0.4f + random(s) * 0.6f; }  // it thinks about the next words
                else { s.wantYaw = a * std::abs(a) * 16.0f * kDeg; s.wantPitch = b * std::abs(b) * 7.0f * kDeg - 1.5f * kDeg; s.nextGlance = 0.5f + random(s) * random(s) * 4.0f; }
                s.wantYaw *= f.lively; s.wantPitch *= f.lively;
                if (std::abs(s.wantYaw - s.glanceYaw) > 14.0f * kDeg && s.blink < 0.0f && random(s) < 0.4f) s.blink = 0.0f;
            }
            const f32 jump = 420.0f * kDeg * dt;
            s.glanceYaw   += std::clamp(s.wantYaw - s.glanceYaw, -jump, jump);
            s.glancePitch += std::clamp(s.wantPitch - s.glancePitch, -jump, jump);

            // ---- the head is never quite still, and nods with what it stresses ----
            const auto wave = [&](f32 seconds, f32 from) { return std::sin(static_cast<f32>(std::fmod(s.clock / seconds, 1.0)) * kTurn + from); };
            const f32 more = s.speaking ? 1.7f : 1.0f;
            const Vec3 sway{ (wave(5.3f, 0) + 0.6f * wave(2.9f, 1)) * 0.8f * more * kDeg, (wave(4.1f, 2) + 0.5f * wave(2.3f, 3)) * 0.55f * more * kDeg - s.now.stress * 3.2f * kDeg, (wave(6.7f, 4) + 0.5f * wave(3.7f, 5)) * 0.6f * more * kDeg };
            s.sway = { ease(s.sway.x, sway.x, dt, 0.09f), ease(s.sway.y, sway.y, dt, 0.09f), ease(s.sway.z, sway.z, dt, 0.09f) };

            // ---- lids ----
            if (s.blink >= 0.0f) { s.blink += dt; if (s.blink > 0.26f) { s.blink = -1.0f; } }
            else if (f.blinks > 0.0f && (s.nextBlink -= dt) <= 0.0f)
            {
                s.blink = 0.0f;
                const f32 mean = 60.0f / f.blinks * (s.speaking ? 0.7f : 1.0f);
                s.nextBlink = random(s) < 0.1f ? 0.35f : std::clamp(-std::log((std::max)(random(s), 1e-3f)) * mean, mean * 0.25f, mean * 3.0f);
            }
            if (s.blink == 0.0f) ++s.blinks;
            f32 lids = 0.0f;
            if (s.blink >= 0.0f) lids = s.blink < 0.07f ? s.blink / 0.07f : s.blink < 0.10f ? 1.0f : (std::max)(1.0f - (s.blink - 0.10f) / 0.16f, 0.0f);

            // ---- mood, then speech ----
            const FaceMoves feels = mood(static_cast<u32>(f.mood));
            for (usize i = 0; i < kFaceMoves; ++i) s.feels[i] = ease(s.feels[i], feels[i] * f.moodStrength, dt, 0.22f);
            FaceMoves m = s.feels;
            const auto at = [&](FaceMove k) -> f32& { return m[static_cast<usize>(k)]; };
            const f32 talk = f.speech;
            if (s.speaking)
            {
                // The mouth is needed for the words: the mood keeps a part of it.
                for (const FaceMove k : { JawOpen, LipsPress, MouthWide, UpperLipUp }) at(k) *= 0.3f;
                for (const FaceMove k : { SmileL, SmileR, FrownL, FrownR }) at(k) *= 0.65f;
            }
            at(JawOpen)      += s.now.open * 0.85f * talk + s.now.teeth * 0.03f;
            at(MouthWide)    += s.now.wide * 0.8f * talk;
            at(MouthRound)   += s.now.round * talk;
            at(LipsPress)    += s.now.press * (std::min)(talk, 1.0f);
            at(LowerLipDown) += s.now.teeth * 0.6f * talk + s.now.open * 0.15f * talk;
            at(UpperLipUp)   += s.now.teeth * 0.3f * talk + s.now.open * 0.12f * talk;
            at(TongueUp)     += s.now.teeth * 0.5f;
            at(BrowInnerUp)  += s.now.stress * 0.45f * f.lively;
            at(BrowOuterUpL) += s.now.stress * 0.35f * f.lively;
            at(BrowOuterUpR) += s.now.stress * 0.35f * f.lively;
            for (const FaceMove k : { BlinkL, BlinkR }) at(k) = (std::max)(at(k), lids);
            if (lids > 0.0f) for (const FaceMove k : { EyeWideL, EyeWideR }) at(k) *= 1.0f - lids;
            // Eyes without bones: the shapes for looking.
            const f32 y = std::clamp((s.eyeYaw - s.headYaw) * s.share + s.glanceYaw, -kLook, kLook) / kLook, p = std::clamp((s.eyePitch - s.headPitch) * s.share + s.glancePitch, -kLook, kLook) / kLook;
            at(LookRight) += (std::max)(y, 0.0f); at(LookLeft) += (std::max)(-y, 0.0f);
            at(LookUp) += (std::max)(p, 0.0f); at(LookDown) += (std::max)(-p, 0.0f);
            for (usize i = 0; i < kFaceMoves; ++i) s.moves[i] = std::clamp(m[i], 0.0f, 1.3f);

            // ---- meshes with shapes and without a skeleton ----
            if (!playing) return;
            if ((s.lookAgain -= dt) <= 0.0f)
            {
                s.lookAgain = 1.0f;
                s.still.clear();
                const auto visit = [&](auto&& self, ecs::EntityId o, u32 depth) -> void {
                    if (!reg.has<SkinnedMeshComponent>(o))
                        if (const auto* mr = reg.tryGet<world::MeshRendererComponent>(o))
                            if (const MeshAsset* mesh = assets.mesh(mr->mesh.id); mesh && !mesh->morphs.empty())
                                if (std::vector<FaceShape> shapes = findShapes(*mesh, f.names); !shapes.empty())
                                {
                                    s.still.push_back({ o, std::move(shapes) });
                                    if (!reg.has<world::MorphComponent>(o)) needMorph.push_back(o);
                                }
                    if (const auto* h = reg.tryGet<world::HierarchyComponent>(o); h && depth < 8) for (const ecs::EntityId c : h->children) if (scene.isValid(c)) self(self, c, depth + 1);
                };
                visit(visit, e, 0);
            }
        });
        for (const ecs::EntityId e : needMorph) if (scene.isValid(e) && !reg.has<world::MorphComponent>(e)) reg.emplace<world::MorphComponent>(e);
        reg.each<FaceComponent>([&](ecs::EntityId, FaceComponent& f) {
            for (const FaceState::Still& o : f.state.ptr->still)
                if (auto* c = scene.isValid(o.entity) ? reg.tryGet<world::MorphComponent>(o.entity) : nullptr)
                {
                    for (const FaceShape& k : o.shapes) world::driveMorph(*c, k.name, 0.0f);
                    for (const FaceShape& k : o.shapes) world::driveMorph(*c, k.name, world::drivenMorph(*c, k.name) + k.weight * f.state.ptr->moves[static_cast<usize>(k.move)]);
                }
        });
        g_stats.milliseconds = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
}
