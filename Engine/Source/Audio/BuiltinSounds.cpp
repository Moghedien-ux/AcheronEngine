// T25.6: a few sounds without files. Names stay: scenes use them.
#include <Acheron/Audio/SpatialAudio.h>
#include <algorithm>
#include <cmath>

namespace acheron::audio
{
    using namespace content;

    namespace
    {
        u32 hashRng(u32& s) { s = s * 1664525u + 1013904223u; return s; }
        f32 whiteNoise(u32& s) { return static_cast<f32>(hashRng(s) & 0xFFFFu) / 32767.5f - 1.0f; }

        AudioClipAsset synthClip(const char* name, f32 durationSec, u32 sampleRate, auto sampleFn)
        {
            AudioClipAsset clip{};
            clip.name       = name;
            clip.sampleRate = sampleRate;
            clip.channels   = 1;
            const usize count = static_cast<usize>(durationSec * sampleRate);
            std::vector<i16> samples(count);
            for (usize i = 0; i < count; ++i)
            {
                const f32 t = static_cast<f32>(i) / static_cast<f32>(sampleRate);
                const f32 s = std::clamp(sampleFn(t, durationSec), -1.0f, 1.0f);
                samples[i] = static_cast<i16>(s * 32767.0f);
            }
            clip.frames = count;
            clip.pcm16  = std::make_shared<const std::vector<i16>>(std::move(samples));
            return clip;
        }

        // T26.1: a loop without a seam: what comes after its end is faded over its beginning. The function is asked for every sample in turn.
        AudioClipAsset synthLoop(const char* name, f32 seconds, u32 rate, f32 loudest, auto next)
        {
            const usize count = static_cast<usize>(seconds * static_cast<f32>(rate)), over = rate / 2;
            std::vector<f32> s(count + over);
            for (usize i = 0; i < s.size(); ++i) s[i] = next(static_cast<f32>(i) / static_cast<f32>(rate));
            for (usize i = 0; i < over; ++i)
            {
                const f32 k = static_cast<f32>(i) / static_cast<f32>(over);
                s[i] = s[i] * std::sqrt(k) + s[count + i] * std::sqrt(1.0f - k);
            }
            s.resize(count);
            f32 peak = 1e-6f;
            for (const f32 v : s) peak = (std::max)(peak, std::abs(v));
            return synthClip(name, seconds, rate, [&, i = usize{ 0 }](f32, f32) mutable { return s[i++] * (loudest / peak); });
        }

        // Two poles that let a band through (state variable filter). wide: 0 narrow .. 1.
        struct Band
        {
            f32 low{ 0.0f }, mid{ 0.0f }, step{ 0.1f };
            void tune(f32 hz, f32 rate) { step = 2.0f * std::sin(kPi * (std::min)(hz / rate, 0.24f)); }
            f32 operator()(f32 in, f32 wide)
            {
                low += step * mid;
                mid += step * (in - low - (0.25f + 1.4f * wide) * mid);
                return mid;
            }
        };
    }

    BuiltinAudioIds registerBuiltinAudio(AssetDatabase& assets)
    {
        BuiltinAudioIds ids{};
        constexpr u32 kRate = 44100;

        // Campfire crackle (warm low rumble + sporadic crisp crackles)
        u32 rng1 = 0x11223344u;
        f32 lp1 = 0.0f;
        ids.campfire = assets.addAudioClip("builtin://audio/campfire", synthClip("Campfire", 3.0f, kRate, [&](f32 t, f32 dur) {
            const f32 env = std::sin((t / dur) * kPi);
            const f32 n = whiteNoise(rng1);
            lp1 = lp1 * 0.96f + n * 0.04f;
            const f32 crackle = (hashRng(rng1) % 4500u == 0u) ? whiteNoise(rng1) * 0.85f : 0.0f;
            return (lp1 * 2.2f + crackle) * (0.5f + 0.5f * env);
        }));

        // Harmonic bell chime
        ids.chime = assets.addAudioClip("builtin://audio/chime", synthClip("Crystal Chime", 1.8f, kRate, [](f32 t, f32) {
            const f32 env = std::exp(-t * 2.8f);
            return (0.55f * std::sin(kTwoPi * 523.25f * t) + 0.30f * std::sin(kTwoPi * 1046.5f * t) + 0.15f * std::sin(kTwoPi * 1567.98f * t)) * env;
        }));

        // Footstep thump
        u32 rng2 = 0x55667788u;
        f32 lp2 = 0.0f;
        ids.footstep = assets.addAudioClip("builtin://audio/footstep", synthClip("Footstep", 0.18f, kRate, [&](f32 t, f32) {
            const f32 env = std::exp(-t * 26.0f);
            lp2 = lp2 * 0.88f + whiteNoise(rng2) * 0.12f;
            return (std::sin(kTwoPi * (110.0f - t * 220.0f) * t) * 0.6f + lp2 * 1.4f) * env;
        }));

        // Rigid-body collision impact
        u32 rng3 = 0x99AABBCCu;
        ids.impact = assets.addAudioClip("builtin://audio/impact", synthClip("Impact", 0.25f, kRate, [&](f32 t, f32) {
            const f32 env = std::exp(-t * 18.0f);
            return (std::sin(kTwoPi * (160.0f * std::exp(-t * 8.0f)) * t) * 0.7f + whiteNoise(rng3) * 0.25f) * env;
        }));

        // Filtered ambient wind
        u32 rng4 = 0xDDEEFF11u;
        f32 lp4 = 0.0f;
        ids.wind = assets.addAudioClip("builtin://audio/wind", synthClip("Ambient Wind", 4.0f, kRate, [&](f32 t, f32 dur) {
            lp4 = lp4 * 0.985f + whiteNoise(rng4) * 0.015f;
            const f32 swell = 0.65f + 0.35f * std::sin(kTwoPi * t / dur);
            return lp4 * 3.5f * swell;
        }));

        // T25.2: four cylinders at 3000 turns a minute: 100 strokes a second, none quite like the other. One second = 25 whole rounds, so it loops.
        ids.engine = assets.addAudioClip("builtin://audio/engine", synthClip("Engine", 1.0f, kRate, [&](f32 t, f32) {
            const f32 turn = t * 100.0f, stroke = turn - std::floor(turn);
            const u32 which = static_cast<u32>(turn) & 3u;
            static constexpr f32 kLoud[4]{ 1.0f, 0.86f, 0.95f, 0.80f }, kTone[4]{ 1.0f, 1.07f, 0.96f, 1.03f };
            const f32 bang = std::exp(-stroke * 5.5f) * kLoud[which];
            const u32 grain = static_cast<u32>(stroke * 441.0f) * 2654435761u ^ (which * 40503u);
            const f32 hiss = static_cast<f32>((grain ^ (grain >> 15)) & 0xffffu) / 32768.0f - 1.0f;
            const f32 body = std::sin(kTwoPi * stroke * kTone[which]) * 0.62f + std::sin(kTwoPi * stroke * 2.0f) * 0.30f + std::sin(kTwoPi * stroke * 5.0f) * 0.10f + hiss * 0.07f;
            return body * bang * (1.0f - std::pow(stroke, 12.0f));
        }));

        // ---- T26.1: weather ----
        // Rain: many small drops far off are a hiss, those close by can be told apart.
        {
            u32 s = 0x7A11C0DEu;
            f32 low = 0.0f, high = 0.0f, last = 0.0f, ring = 0.0f, turn = 0.0f, hz = 0.0f, fade = 0.0f;
            constexpr u32 kRainRate = 32000;
            ids.rain = assets.addAudioClip("builtin://audio/rain", synthLoop("Rain", 6.0f, kRainRate, 0.72f, [&](f32) {
                const f32 n = whiteNoise(s);
                low += (n - low) * 0.52f;
                high = 0.93f * (high + low - last);
                last = low;
                if (hashRng(s) % 900u == 0u)
                {
                    ring = 0.35f + 0.65f * static_cast<f32>((hashRng(s) >> 8) & 0xffu) / 255.0f;
                    hz   = 1100.0f + 14.0f * static_cast<f32>((hashRng(s) >> 8) & 0xffu);
                    fade = std::exp(-1.0f / (kRainRate * (0.0016f + 0.0000160f * static_cast<f32>((hashRng(s) >> 8) & 0xffu))));
                }
                turn += hz / kRainRate;
                ring *= fade;
                return high * 0.55f + ring * std::sin(kTwoPi * turn) * 0.5f;
            }));
        }
        // Strong wind: noise through two bands that go up and down with the gusts; whole gusts fit the loop.
        {
            u32 s = 0x3C6EF372u;
            Band a, b;
            u32 at = 0;
            f32 gust = 0.5f;
            constexpr f32 kGaleRate = 24000.0f, kLong = 12.0f;
            ids.gale = assets.addAudioClip("builtin://audio/gale", synthLoop("Gale", kLong, 24000, 0.8f, [&](f32 t) {
                if (at++ % 32u == 0u)
                {
                    const f32 p = kTwoPi * t / kLong;
                    gust = std::clamp(0.52f + 0.24f * std::sin(p * 2.0f) + 0.17f * std::sin(p * 5.0f + 1.3f) + 0.10f * std::sin(p * 11.0f + 0.4f), 0.05f, 1.0f);
                    a.tune(130.0f + 330.0f * gust, kGaleRate);
                    b.tune(380.0f + 780.0f * gust * gust, kGaleRate);
                }
                const f32 n = whiteNoise(s);
                return (a(n, 0.35f) * 0.9f + b(n, 0.10f) * 0.28f * gust) * (0.35f + 0.65f * gust);
            }));
        }
        // Thunder close by: the crack of the nearest piece of the bolt, then the claps of the others, later and later, and what the hills give back.
        {
            u32 s = 0x9E3779B1u;
            struct Clap { f32 at, power, hz, fade; };
            std::vector<Clap> claps;
            const auto part = [&s] { return static_cast<f32>((hashRng(s) >> 8) & 0xffffu) / 65535.0f; };
            for (u32 i = 0; i < 7; ++i)  claps.push_back({ 0.02f + 0.045f * static_cast<f32>(i) * (0.6f + 0.8f * part()), 1.0f - 0.09f * static_cast<f32>(i), 2600.0f - 240.0f * static_cast<f32>(i), 0.05f + 0.05f * part() });
            for (u32 i = 0; i < 26; ++i)
            {
                const f32 at = 0.35f + 6.2f * std::pow(part(), 1.5f);
                claps.push_back({ at, 0.95f * std::exp(-at * 0.42f) * (0.45f + 0.55f * part()), 70.0f + 420.0f * std::exp(-at * 0.55f) * part(), 0.22f + 0.5f * part() });
            }
            constexpr f32 kThunderRate = 32000.0f;
            std::vector<Band> bands(claps.size());
            for (usize k = 0; k < claps.size(); ++k) bands[k].tune(claps[k].hz, kThunderRate);
            f32 rumble = 0.0f, sub = 0.0f, peak = 1e-6f;
            std::vector<f32> out(static_cast<usize>(9.0f * kThunderRate));
            for (usize i = 0; i < out.size(); ++i)
            {
                const f32 t = static_cast<f32>(i) / kThunderRate, n = whiteNoise(s);
                f32 v = 0.0f;
                for (usize k = 0; k < claps.size(); ++k)
                {
                    const Clap& c = claps[k];
                    const f32 since = t - c.at;
                    if (since < 0.0f || since > c.fade * 5.0f) continue;
                    const f32 rise = (std::min)(since / (c.fade * 0.08f), 1.0f);
                    v += bands[k](n, 0.8f) * c.power * rise * std::exp(-since / c.fade) * (c.hz > 900.0f ? 1.0f : 2.4f);
                }
                sub += (n - sub) * 0.012f;
                rumble += (sub - rumble) * 0.05f;
                v += rumble * 5.0f * (std::min)(t / 0.4f, 1.0f) * std::exp(-t * 0.42f);
                out[i] = v * std::clamp((9.0f - t) / 1.5f, 0.0f, 1.0f);
                peak = (std::max)(peak, std::abs(out[i]));
            }
            ids.thunder = assets.addAudioClip("builtin://audio/thunder", synthClip("Thunder", 9.0f, static_cast<u32>(kThunderRate), [&, i = usize{ 0 }](f32, f32) mutable {
                const f32 v = out[i++] / peak;
                return std::tanh(v * 2.2f) * 0.93f; }));
        }

        return ids;
    }

}
