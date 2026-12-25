// Self-test of sounds in a world (T25.6): a small scene is played frame by frame, and what comes out of the mixer is measured.
#include <Acheron/Audio/SpatialAudio.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <set>

namespace acheron::audio
{
    using namespace world;
    using ecs::EntityId;

    namespace
    {
        struct World : NonCopyable
        {
            content::AssetDatabase& assets;
            Scene scene;
            SpatialAudio audio;
            DVec3 ear{ 0, 1.6, 0 };
            f64 time{ 0.0 };

            explicit World(content::AssetDatabase& a) : assets(a) { audio.record({}); audio.setMuted(false); audio.beginPlay(scene, assets); }
            void run(f32 seconds, const std::function<void(f32)>& each = {}, bool frozen = false)
            {
                constexpr f32 dt = 1.0f / 60.0f;
                for (i32 n = static_cast<i32>(seconds * 60.0f + 0.5f); n > 0; --n, time += dt)
                {
                    if (each) each(dt);
                    scene.updateTransforms();
                    audio.update(scene, assets, dt, ear.toFloat(), { 0, 0, 1 }, { 0, 1, 0 }, true, frozen);
                }
            }
            // The highest value of the last seconds, 0..32767, of the left or right side.
            i32 peak(f32 seconds, i32 side = -1) const
            {
                const std::vector<i16>& r = audio.recorded();
                i32 most = 0;
                for (usize i = r.size() - (std::min)(r.size(), static_cast<usize>(seconds * kMixRate) * 2); i < r.size(); ++i) if (side < 0 || static_cast<i32>(i & 1) == side) most = (std::max)(most, std::abs(static_cast<i32>(r[i])));
                return most;
            }
            EntityId box(const char* name, const Vec3& at, const Vec3& half, const char* material)
            {
                const EntityId e = scene.createEntity(name);
                scene.transform(e).position = at;
                auto& c = scene.registry().emplace<ColliderComponent>(e);
                c.halfExtents = half;
                c.material = material;
                scene.updateTransforms();
                return e;
            }
        };

        // A file with one level all the way: what is heard says which one it was.
        std::string level(content::AssetDatabase& assets, i32 value, f32 seconds)
        {
            const std::string path = std::format("selftest://level_{}_{}.wav", value, static_cast<i32>(seconds * 1000.0f));
            content::AudioClipAsset c;
            c.sampleRate = kMixRate;
            c.frames = static_cast<u64>(seconds * kMixRate + 0.5f);
            c.pcm16 = std::make_shared<const std::vector<i16>>(c.frames, static_cast<i16>(value));
            (void)assets.addAudioClip(path, std::move(c));
            return path;
        }
        u64 put(content::AssetDatabase& assets, const char* path, const std::string& json)
        {
            const u64 id = assets.addSound(path, {});
            std::string error;
            return updateSoundAsset(assets, id, json, error) ? id : 0;
        }
        bool about(i32 value, f32 want, f32 by = 0.04f) { return std::abs(static_cast<f32>(value) - want) <= want * by + 12.0f; }
        constexpr f32 kMiddle = 0.7071f;  // of a sound ahead, in each ear
    }

    std::string checkSpatialAudio(content::AssetDatabase& assets, std::string& report)
    {
        const std::string a = level(assets, 4000, 0.05f), b = level(assets, 8000, 0.05f), c = level(assets, 12000, 0.05f), wood = level(assets, 6000, 0.05f), loop = level(assets, 4000, 1.0f);
        Sound s;
        s.in3D = false;
        s.fadeOut = 0.02f;
        s.layers.push_back({});
        const auto files = [](std::initializer_list<std::string> f) { std::vector<SoundFile> out; for (const std::string& p : f) out.push_back({ p }); return out; };
        {   // never the same file twice; one by one; a word; not too many; a pause
            World w(assets);
            s.layers[0].cases = { { "", files({ a, b, c }) }, { "Wood", files({ wood }) } };
            s.layers[0].by = "ground";
            const u64 some = put(assets, "selftest://Some.achsound", writeSound(s));
            i32 last = 0;
            std::set<i32> heard;
            for (u32 i = 0; i < 30; ++i)
            {
                (void)w.audio.play(assets, { some });
                w.run(0.1f);
                const i32 p = w.peak(0.1f);
                if (std::abs(p - last) < 1000) return std::format("the same file twice in a row ({})", p);
                last = p;
                heard.insert((p + 2000) / 4000);
            }
            if (heard.size() != 3) return std::format("{} of 3 files are heard, the last with {}", heard.size(), last);
            SoundCall call{ some };
            call.words = { { "ground", "Wood" } };
            (void)w.audio.play(assets, call);
            w.run(0.1f);
            if (!about(w.peak(0.1f), 6000.0f)) return std::format("on wood: {} instead of 6000", w.peak(0.1f));

            s.layers[0].order = SoundOrder::InOrder;
            s.layers[0].volumeLow = s.layers[0].volumeHigh = -6.0f;
            s.layers[0].curves = { { "speed", CurveTarget::Volume, { { 0, -6 }, { 10, 6 } } } };
            s.pause = 0.25f;
            const u64 order = put(assets, "selftest://Order.achsound", writeSound(s));
            const f32 want[4] = { 4000, 8000, 12000, 4000 };
            for (const f32 v : want)
            {
                SoundCall k{ order };
                k.numbers = { { "speed", 10.0f } };
                (void)w.audio.play(assets, k);
                if (w.audio.play(assets, k)) return "it can be heard again before its pause is over";
                w.run(0.3f);
                if (!about(w.peak(0.3f), v)) return std::format("in order, 6 dB lower and 6 higher: {} instead of {}", w.peak(0.3f), v);
            }
            s.layers[0] = {};
            s.layers[0].cases = { { "", files({ loop }) } };
            s.layers[0].loops = true;
            s.pause = 0.0f;
            s.most = 3;
            const u64 many = put(assets, "selftest://Many.achsound", writeSound(s));
            u64 lastOne = 0;
            for (u32 i = 0; i < 10; ++i) { lastOne = w.audio.play(assets, { many }); w.run(0.1f); }
            if (w.audio.stats().activeVoices != 3 || !about(w.peak(0.05f), 12000.0f)) return std::format("{} of at most 3 play, level {}", w.audio.stats().activeVoices, w.peak(0.05f));
            w.audio.stop(lastOne);
            w.run(0.1f);
            if (w.audio.stats().activeVoices != 2 || w.audio.isPlaying(lastOne)) return "a stopped sound goes on";
            w.run(0.5f, {}, true);
            if (w.peak(0.05f) > 4) return "behind the menu the world is still heard";
        }
        {   // where it is, how far, behind a wall, a source that ends
            World w(assets);
            s.in3D = true;
            s.reverb = 0.0f;
            s.nearest = 2.0f;
            s.farthest = 22.0f;
            s.most = 8;
            const u64 there = put(assets, "selftest://There.achsound", writeSound(s));
            const EntityId e = w.scene.createEntity("Source");
            w.scene.transform(e).position = { 4, 1.6f, 0 };
            auto& src = w.scene.registry().emplace<AudioSourceComponent>(e);
            src.sound.id = there;
            src.volume = 1.0f;
            src.playing = true;
            w.run(0.5f);
            const f32 at4 = 4000.0f * 0.5f * (1.0f - 0.01f);
            if (!about(w.peak(0.1f, 1), at4) || w.peak(0.1f, 0) > 40) return std::format("4 m to the right: {} left, {} right, not {:.0f}", w.peak(0.1f, 0), w.peak(0.1f, 1), at4);
            const EntityId wall = w.box("Wall", { 2, 1.6f, 0 }, { 0.1f, 3, 3 }, "Stone");
            w.run(1.5f);
            if (w.audio.stats().occludedSources != 1 || !about(w.peak(0.1f, 1), at4 * 0.45f, 0.06f)) return std::format("behind a wall: {} instead of {:.0f}", w.peak(0.1f, 1), at4 * 0.45f);
            w.scene.destroyEntity(wall);
            w.scene.transform(e).position = { 0, 1.6f, 30 };
            w.run(0.5f);
            if (w.peak(0.1f) > 4) return "it is heard farther than it should be";
            const EntityId once = w.scene.createEntity("Once");
            auto& o = w.scene.registry().emplace<AudioSourceComponent>(once);
            o.clip.id = content::AssetDatabase::idFromPath(a);
            o.loop = false;
            o.playing = true;
            w.run(0.3f);
            if (w.scene.registry().get<AudioSourceComponent>(once).playing) return "a source does not notice that its sound is over";
        }
        {   // zones, and what the walls say without them
            World w(assets);
            const EntityId hall = w.scene.createEntity("Hall");
            w.scene.transform(hall).position = { 20, 1.6f, 0 };
            auto& z = w.scene.registry().emplace<SoundZoneComponent>(hall);
            z.size = { 10, 10, 10 };
            z.ambience.id = assets.sound(content::AssetDatabase::idFromPath("selftest://Many.achsound"))->id;
            w.run(0.5f);
            if (w.audio.stats().reverb.volume != 0.0f || w.audio.stats().activeVoices != 0) return "there is reverb in the open";
            w.ear.x = 16.0;
            w.run(0.5f);
            const f32 half = w.audio.stats().reverb.volume;
            const i32 quiet = w.peak(0.05f);
            w.ear.x = 20.0;
            w.run(0.5f);
            if (!about(quiet, 2000.0f) || !about(w.peak(0.05f), 4000.0f) || std::abs(half - 0.2f) > 0.02f || std::abs(w.audio.stats().reverb.volume - 0.4f) > 0.01f)
                return std::format("in a hall: ambience {} and {}, reverb {:.2f} and {:.2f}", quiet, w.peak(0.05f), half, w.audio.stats().reverb.volume);
            w.ear.x = 0.0;
            w.run(0.8f);
            if (w.audio.stats().activeVoices != 0) return "the ambience of a zone goes on outside";
            for (const auto& [at, size] : std::initializer_list<std::pair<Vec3, Vec3>>{ { { 0, 0, 0 }, { 4, 0.1f, 4 } }, { { 0, 4, 0 }, { 4, 0.1f, 4 } }, { { 4, 2, 0 }, { 0.1f, 2, 4 } }, { { -4, 2, 0 }, { 0.1f, 2, 4 } }, { { 0, 2, 4 }, { 4, 2, 0.1f } }, { { 0, 2, -4 }, { 4, 2, 0.1f } } })
                (void)w.box("Room", at, size, "Stone");
            w.run(0.8f);
            const ReverbSetup r = w.audio.stats().reverb;
            if (r.volume < 0.2f || r.decay < 0.5f || r.decay > 2.5f) return std::format("a closed room of 8 x 8 x 4 m: reverb {:.2f}, {:.2f} s", r.volume, r.decay);
            // Somebody listens, standing on the floor, with a body: hears from the head, not through the own body, and the floor is no rim of the zone.
            const EntityId who = w.box("Who", { 1, 0.1f, 0 }, { 0.4f, 1.8f, 0.4f }, "Stone");
            w.scene.registry().emplace<CharacterControllerComponent>(who);
            w.scene.registry().emplace<AudioListenerComponent>(who);
            w.run(0.8f);
            const ReverbSetup own = w.audio.stats().reverb;
            if (std::abs(own.decay - r.decay) > 0.35f || std::abs(own.volume - r.volume) > 0.06f) return std::format("a listener with a body: reverb {:.2f}, {:.2f} s instead of {:.2f}, {:.2f} s", own.volume, own.decay, r.volume, r.decay);
            w.scene.transform(hall).position = { 0, 2.1f, 0 };
            z.size = { 7.8f, 4, 7.8f };
            z.ambience = {};
            w.run(0.5f);
            if (std::abs(w.audio.stats().reverb.volume - 0.4f) > 0.01f) return std::format("on the floor of a hall: reverb {:.2f}", w.audio.stats().reverb.volume);
            SoundCall near1;
            near1.sound = content::AssetDatabase::idFromPath("selftest://Many.achsound");
            near1.at = { 1, 0.1f, 1.5f };
            (void)w.audio.play(assets, near1);
            w.run(0.1f);
            if (w.audio.stats().occludedSources != 0) return "the body of the listener is a wall";
        }
        {   // steps: how many, and on what
            World w(assets);
            Sound step;
            step.reverb = 0.0f;
            step.nearest = 5.0f;
            step.blocked = false;
            step.layers.push_back({});
            step.layers[0].by = "ground";
            step.layers[0].cases = { { "", files({ a }) }, { "Wood", files({ b }) }, { "Water", files({ c }) } };
            const u64 id = put(assets, "selftest://Steps.achsound", writeSound(step));
            const EntityId planks = w.box("Planks", { 0, -0.5f, 0 }, { 50, 0.5f, 50 }, "Wood");
            const EntityId who = w.scene.createEntity("Walker");
            auto& cc = w.scene.registry().emplace<CharacterControllerComponent>(who);
            cc.grounded = true;
            cc.ground = planks;
            w.scene.registry().emplace<FootstepsComponent>(who).sound.id = id;
            const auto walk = [&](f32 speed) { return [&w, who, speed](f32 dt) { auto& t = w.scene.transform(who); t.position.z += speed * dt; w.ear = DVec3(t.position) + DVec3{ 0, 1.6, 0 }; }; };
            w.run(5.0f, walk(2.0f));
            const u32 steps = w.audio.stats().steps;
            const i32 onWood = w.peak(2.0f);
            w.run(1.0f);
            if (steps < 10 || steps > 12 || w.audio.stats().steps != steps) return std::format("{} steps in 10 m, then {} standing", steps, w.audio.stats().steps - steps);
            w.scene.registry().get<CharacterControllerComponent>(who).inWater = 0.2f;
            w.run(3.0f, walk(2.0f));
            if (!(w.peak(1.5f) > onWood * 1.3f) || w.peak(1.0f, 0) == 0) return std::format("steps on wood {}, in water {}", onWood, w.peak(1.5f));
        }
        {   // music: the change comes on the bar, to the sample, and the same track goes on
            World w(assets);
            const std::string calm = level(assets, 3000, 8.0f), drums = level(assets, 9000, 8.0f);
            Music m;
            m.beatsPerMinute = 120.0f;
            m.states = { { "Calm", "", { { calm } } }, { "Fight", "enemies > 0", { { calm }, { drums } } } };
            m.states[0].fade = 0.5f;
            m.states[1].fade = 0.0f;
            const u64 id = put(assets, "selftest://Song.achmusic", writeMusic(m));
            bool fight = false;
            w.audio.fact = [&](const std::string& what) { return fight && what == "enemies > 0"; };
            w.audio.playMusic(assets, id);
            w.run(3.1f);
            const std::vector<i16>& r = w.audio.recorded();
            const auto first = [&](i32 value) { for (usize i = 0; i < r.size(); i += 2) if (r[i] >= value) return static_cast<i64>(i / 2); return i64{ -1 }; };
            const i64 start = first(1500);
            fight = true;
            w.run(3.0f);
            const i64 change = first(6000);
            if (start < 0 || change - start != 4 * static_cast<i64>(kMixRate) || w.audio.musicState() != "Fight") return std::format("music began at {} and changed {} samples later, not {}", start, change - start, 4 * kMixRate);
            for (i64 i = start + 10; i < change; ++i) if (r[static_cast<usize>(i) * 2] != r[static_cast<usize>(start + 10) * 2]) return "a track that goes on is not even";
            fight = false;
            w.run(3.0f);
            if (!about(w.peak(0.3f), 3000.0f, 0.03f) || w.audio.stats().activeVoices != 1) return std::format("after the fight: {}", w.peak(0.3f));
            w.audio.setBusVolume("Music", 0.5f);
            w.run(0.3f);
            if (!about(w.peak(0.1f), 1500.0f, 0.03f)) return "the volume of the player does not count";
            w.audio.stopMusic(0.2f);
            w.run(0.5f);
            if (w.peak(0.1f) > 4) return "music does not stop";
        }
        {   // T26.1: weather
            World w(assets);
            WeatherNow& now = w.scene.weatherNow();
            now.active = true;
            now.volume = 1.0f;
            now.rain   = 0.1f;
            w.run(1.0f);
            const i32 little = w.peak(0.5f);
            now.rain = 1.0f;
            w.run(1.0f);
            const i32 much = w.peak(0.5f);
            now.rain = 0.0f;
            w.run(2.0f);
            if (!(little > 100) || !(much > little * 2) || w.peak(0.5f) > 4) return std::format("rain: {} a little, {} much, {} after it", little, much, w.peak(0.5f));
            now.wind = 32.0f;
            w.run(1.0f);
            if (!(w.peak(0.5f) > 1000)) return std::format("a storm of {} m/s can not be heard: {}", now.wind, w.peak(0.5f));
            now.wind = 0.0f;
            w.run(2.0f);
            WeatherStrike& strike = now.strikes.emplace_back();
            strike.foot     = { 0, 0, 686 };  // two seconds away
            strike.top      = 0.0f;
            strike.distance = 686.0f;
            strike.bolt     = true;
            f32 heard = -1.0f, age = 0.0f;
            w.run(4.0f, [&](f32 dt) { now.strikes[0].age = age += dt; if (heard < 0.0f && w.peak(0.05f) > 200) heard = age; });
            if (!(heard > 1.95f && heard < 2.3f)) return std::format("thunder from 686 m is heard after {} s", heard);
            report += std::format(" | rain {} to {}, thunder after {:.2f} s", little, much, heard);
        }
        {   // T26.13: a line in the language that is spoken; a bang lowers the wind, not a voice
            const std::string line = level(assets, 3000, 0.3f), german = spokenPath(line, "de");
            if (german != "selftest://level_3000_300.de.wav" || !spokenPath("no.folder/file", "de").empty()) return "the German file is looked for at " + german;
            content::AudioClipAsset copy = *assets.audioClip(content::AssetDatabase::idFromPath(level(assets, 9000, 0.3f)));
            const u32 already = recordedLines(assets, "de");  // of the project itself
            (void)assets.addAudioClip(german, std::move(copy));
            const u64 id = content::AssetDatabase::idFromPath(line);
            const std::string was = spokenLanguage();
            World w(assets);
            i32 heard[3]{};
            for (u32 i = 0; i < 3; ++i)
            {
                setSpokenLanguage(i == 0 ? "" : i == 1 ? "de-AT" : "fr");
                SoundCall call{ id };
                call.flat = true;
                (void)w.audio.play(assets, call);
                w.run(0.2f);
                heard[i] = w.peak(0.1f);
                w.run(0.3f);
            }
            setSpokenLanguage(was);
            if (!about(heard[0], 3000.0f) || !about(heard[1], 9000.0f) || !about(heard[2], 3000.0f) || recordedLines(assets, "de") != already + 1)
                return std::format("the line is heard with {}, {} and {} instead of 3000, 9000, 3000; {} are recorded in German", heard[0], heard[1], heard[2], recordedLines(assets, "de"));

            Sound wind, speech, bang;
            wind.in3D = speech.in3D = bang.in3D = false;
            wind.bus = "Ambience"; speech.bus = "Voice"; bang.volume = 18.0f;
            for (Sound* k : { &wind, &speech, &bang }) k->layers.push_back({});
            wind.layers[0].loops = speech.layers[0].loops = true;
            wind.layers[0].cases = { { "", files({ level(assets, 2000, 1.0f) }) } };
            speech.layers[0].cases = { { "", files({ level(assets, 200, 1.0f) }) } };
            bang.layers[0].cases = { { "", files({ level(assets, 16000, 0.5f) }) } };
            const u64 all[3]{ put(assets, "selftest://Wind13.achsound", writeSound(wind)), put(assets, "selftest://Speech13.achsound", writeSound(speech)), put(assets, "selftest://Bang13.achsound", writeSound(bang)) };
            for (const bool on : { true, false })
            {
                World k(assets);
                k.audio.window = on;
                (void)k.audio.play(assets, { all[0] });
                k.run(0.3f);
                const i32 before = k.peak(0.1f);
                (void)k.audio.play(assets, { all[2] });
                k.run(0.4f);
                const i32 loud = k.peak(0.1f);
                k.run(2.5f);
                const i32 after = k.peak(0.1f);
                // +18 dB on -6: 12, so 20 above the loudest that may be, which is 13045
                if (!about(before, 2000.0f) || !about(after, 2000.0f) || (on && !about(loud, 13045.0f + 200.0f, 0.08f)) || std::abs(k.audio.stats().mostPushed - (on ? 19.8f : 0.0f)) > 0.6f)
                    return std::format("wind {} before a bang, {} with it, {} after it; lowered by {:.1f} dB", before, loud, after, k.audio.stats().mostPushed);
            }
        }
        {   // what a busy scene costs the game
            World w(assets);
            for (u32 i = 0; i < 300; ++i)
            {
                const EntityId e = w.scene.createEntity("S");
                w.scene.transform(e).position = { std::sin(static_cast<f32>(i)) * static_cast<f32>(i % 20), 1.0f, std::cos(static_cast<f32>(i)) * static_cast<f32>(i % 20) };
                auto& src = w.scene.registry().emplace<AudioSourceComponent>(e);
                src.clip.id = content::AssetDatabase::idFromPath(loop);
                src.playing = true;
            }
            w.run(0.2f);
            f64 ms = 0.0;
            for (u32 i = 0; i < 30; ++i) { w.run(1.0f / 60.0f); ms += w.audio.stats().milliseconds; }
            report += std::format(" | 300 sources: {:.2f} ms per frame with the mixing ({} heard)", ms / 30.0, w.audio.stats().heard);
        }
        return {};
    }
}
