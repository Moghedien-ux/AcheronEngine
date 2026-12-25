// T26.7: see Voice.h. Every 20 ms the resonances of the throat are taken from the sound (linear prediction: Atal & Hanauer, "Speech Analysis and
// Synthesis by Linear Prediction of the Speech Wave", 1971) and compared with those of ten vowels (Peterson & Barney, "Control Methods Used in a
// Study of the Vowels", 1952) for throats of several lengths; the length that fits the whole recording best is the speaker's.
#include <Acheron/Audio/Voice.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>

namespace acheron::audio
{
    namespace
    {
        constexpr f32 kPi2 = 6.28318531f;
        constexpr u32 kRate = 16000, kHop = 320, kWindow = 512, kOrder = 18, kPoints = 40, kScales = 9;
        constexpr f32 scaleOf(u32 i) { return 0.88f + 0.05f * static_cast<f32>(i); }  // of the resonances: men about 1, children 1.28

        struct Vowel { f32 f1, f2, f3, open, wide, round; };
        constexpr Vowel kVowels[] = {
            { 270, 2290, 3010, 0.12f, 0.90f, 0.00f },  // see
            { 390, 1990, 2550, 0.28f, 0.55f, 0.00f },  // sit
            { 530, 1840, 2480, 0.48f, 0.45f, 0.00f },  // set
            { 660, 1720, 2410, 0.75f, 0.45f, 0.00f },  // sat
            { 730, 1090, 2440, 0.90f, 0.05f, 0.00f },  // father
            { 570,  840, 2410, 0.62f, 0.00f, 0.55f },  // saw
            { 440, 1020, 2240, 0.32f, 0.00f, 0.60f },  // book
            { 300,  870, 2240, 0.15f, 0.00f, 1.00f },  // you
            { 640, 1190, 2390, 0.55f, 0.05f, 0.05f },  // sun
            { 490, 1350, 1690, 0.32f, 0.00f, 0.40f },  // bird
        };
        constexpr u32 kVowelCount = static_cast<u32>(std::size(kVowels));

        f32 step(f32 a, f32 b, f32 x) { const f32 t = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }
        f32 pointHz(u32 i) { return 700.0f * (std::pow(10.0f, (270.0f + (2100.0f - 270.0f) * static_cast<f32>(i) / (kPoints - 1)) / 2595.0f) - 1.0f); }  // mel: 190 .. 3800 Hz

        using Envelope = std::array<f32, kPoints>;
        void centre(Envelope& e)  // no mean, length 1
        {
            f32 mean = 0.0f, length = 0.0f;
            for (const f32 v : e) mean += v / kPoints;
            for (f32& v : e) { v -= mean; length += v * v; }
            length = 1.0f / std::sqrt((std::max)(length, 1e-9f));
            for (f32& v : e) v *= length;
        }

        struct Tables
        {
            std::array<Envelope, kVowelCount * kScales> vowels;
            std::array<std::array<f32, 2 * (kOrder + 1)>, kPoints> waves;
            std::array<f32, kWindow> window;
            Tables()
            {
                for (u32 s = 0; s < kScales; ++s)
                    for (u32 v = 0; v < kVowelCount; ++v)
                    {
                        Envelope& e = vowels[s * kVowelCount + v];
                        const f32 k = scaleOf(s), f[5] = { kVowels[v].f1 * k, kVowels[v].f2 * k, kVowels[v].f3 * k, 3500.0f * k, 4500.0f * k };
                        const f32 b[5] = { 70, 90, 140, 220, 300 };
                        for (u32 i = 0; i < kPoints; ++i)
                        {
                            const f32 hz = pointHz(i);
                            f32 db = 0.0f;
                            for (u32 n = 0; n < 5; ++n)
                                db -= 10.0f * std::log10(((hz - f[n]) * (hz - f[n]) + b[n] * b[n]) * ((hz + f[n]) * (hz + f[n]) + b[n] * b[n]) / std::pow(f[n] * f[n] + b[n] * b[n], 2.0f));
                            e[i] = (std::max)(db, -60.0f);
                        }
                        centre(e);
                    }
                for (u32 i = 0; i < kPoints; ++i)
                    for (u32 n = 0; n <= kOrder; ++n)
                    {
                        waves[i][2 * n]     = std::cos(kPi2 * pointHz(i) / kRate * static_cast<f32>(n));
                        waves[i][2 * n + 1] = std::sin(kPi2 * pointHz(i) / kRate * static_cast<f32>(n));
                    }
                for (u32 i = 0; i < kWindow; ++i) window[i] = 0.54f - 0.46f * std::cos(kPi2 * (static_cast<f32>(i) + 0.5f) / kWindow);
            }
        };

        std::vector<f32> toMono16k(const i16* in, usize frames, u32 channels, u32 rate)
        {
            const f64 ratio = static_cast<f64>(rate) / kRate;
            const f64 cut = (std::min)(1.0, 1.0 / ratio) * 0.94;  // of the lower of both rates
            const i64 reach = static_cast<i64>(std::ceil(10.0 / cut));
            std::vector<f32> out(static_cast<usize>(static_cast<f64>(frames) / ratio));
            // The filter by 64ths of a sample.
            std::vector<f32> taps(static_cast<usize>((2 * reach + 1) * 64));
            for (i64 p = 0; p < 64; ++p)
                for (i64 k = -reach; k <= reach; ++k)
                {
                    const f64 x = static_cast<f64>(k) - static_cast<f64>(p) / 64.0, w = x / (static_cast<f64>(reach) + 1.0);
                    const f64 a = 3.14159265358979 * x * cut;
                    taps[static_cast<usize>(p * (2 * reach + 1) + k + reach)] = static_cast<f32>(cut * (std::abs(a) < 1e-9 ? 1.0 : std::sin(a) / a) * (0.5 + 0.5 * std::cos(3.14159265358979 * w)));
                }
            std::vector<f32> mono(frames);
            for (usize i = 0; i < frames; ++i)
            {
                f32 v = 0.0f;
                for (u32 c = 0; c < channels; ++c) v += in[i * channels + c];
                mono[i] = v / static_cast<f32>(channels) / 32768.0f;
            }
            for (usize i = 0; i < out.size(); ++i)
            {
                const f64 at = static_cast<f64>(i) * ratio;
                const i64 whole = static_cast<i64>(at);
                const f32* t = taps.data() + static_cast<i64>((at - static_cast<f64>(whole)) * 64.0) * (2 * reach + 1);
                f32 v = 0.0f;
                for (i64 k = (std::max)(-reach, -whole); k <= reach && whole + k < static_cast<i64>(frames); ++k) v += mono[static_cast<usize>(whole + k)] * t[k + reach];
                out[i] = v;
            }
            return out;
        }

        void smooth(std::vector<f32>& v, f32 frames)  // a bell of this width
        {
            const i32 reach = static_cast<i32>(std::ceil(frames * 2.5f)), n = static_cast<i32>(v.size());
            std::vector<f32> out(v.size());
            for (i32 i = 0; i < n; ++i)
            {
                f32 sum = 0.0f, all = 0.0f;
                for (i32 k = -reach; k <= reach; ++k)
                {
                    const f32 w = std::exp(-0.5f * static_cast<f32>(k * k) / (frames * frames));
                    all += w;
                    if (i + k >= 0 && i + k < n) sum += w * v[static_cast<usize>(i + k)];
                }
                out[static_cast<usize>(i)] = sum / all;
            }
            v.swap(out);
        }
        u8 byteOf(f32 v) { return static_cast<u8>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }
    }

    MouthNow VoiceShapes::at(f32 seconds) const noexcept
    {
        const f32 x = seconds * kVoiceRate - 0.5f;
        if (!(x > -1.0f) || x >= static_cast<f32>(frames.size())) return {};
        const f32 floor = std::floor(x), t = x - floor;
        const i64 i = static_cast<i64>(floor);
        const VoiceFrame none{};
        const VoiceFrame& a = i >= 0 ? frames[static_cast<usize>(i)] : none;
        const VoiceFrame& b = i + 1 < static_cast<i64>(frames.size()) ? frames[static_cast<usize>(i + 1)] : none;
        const auto mix = [&](u8 VoiceFrame::* m) { return (static_cast<f32>(a.*m) * (1.0f - t) + static_cast<f32>(b.*m) * t) / 255.0f; };
        return { mix(&VoiceFrame::open), mix(&VoiceFrame::wide), mix(&VoiceFrame::round), mix(&VoiceFrame::press), mix(&VoiceFrame::teeth), mix(&VoiceFrame::stress) };
    }

    VoiceShapes readVoice(const i16* samples, usize count, u32 channels, u32 rate)
    {
        VoiceShapes out;
        if (!samples || !count || !channels || rate < 4000) return out;
        static const Tables tables;
        const std::vector<f32> sound = toMono16k(samples, count, channels, rate);
        const usize n = (sound.size() + kHop - 1) / kHop;
        if (!n) return out;
        const auto sampleAt = [&](i64 i) { return i >= 0 && i < static_cast<i64>(sound.size()) ? sound[static_cast<usize>(i)] : 0.0f; };

        std::vector<f32> db(n), high(n);
        std::vector<Envelope> env(n);
        std::array<f32, kWindow> w{};
        for (usize i = 0; i < n; ++i)
        {
            const i64 from = static_cast<i64>(i * kHop + kHop / 2) - kWindow / 2;
            f32 energy = 0.0f, rough = 0.0f, last = sampleAt(from - 1);
            for (u32 k = 0; k < kWindow; ++k)
            {
                const f32 s = sampleAt(from + k);
                const f32 d = s - 0.95f * last;
                energy += s * s; rough += (s - last) * (s - last);
                w[k] = d * tables.window[k];
                last = s;
            }
            db[i]   = 10.0f * std::log10(energy / kWindow + 1e-10f);
            high[i] = rough / (energy + 1e-9f);           // 2 (1 - cos w): 0.15 at 1 kHz, 2 at 4 kHz, 4 at 8 kHz
            // linear prediction by Levinson and Durbin
            std::array<f64, kOrder + 1> r{}, a{};
            for (u32 l = 0; l <= kOrder; ++l) for (u32 k = l; k < kWindow; ++k) r[l] += static_cast<f64>(w[k]) * w[k - l];
            r[0] = r[0] * 1.0001 + 1e-9;
            a[0] = 1.0;
            f64 rest = r[0];
            for (u32 m = 1; m <= kOrder; ++m)
            {
                f64 k = r[m];
                for (u32 j = 1; j < m; ++j) k += a[j] * r[m - j];
                k = -k / rest;
                std::array<f64, kOrder + 1> b = a;
                for (u32 j = 1; j < m; ++j) b[j] = a[j] + k * a[m - j];
                b[m] = k;
                a = b;
                rest *= 1.0 - k * k;
            }
            for (u32 p = 0; p < kPoints; ++p)
            {
                f32 re = 0.0f, im = 0.0f;
                for (u32 j = 0; j <= kOrder; ++j) { re += static_cast<f32>(a[j]) * tables.waves[p][2 * j]; im += static_cast<f32>(a[j]) * tables.waves[p][2 * j + 1]; }
                env[i][p] = -10.0f * std::log10(re * re + im * im + 1e-9f);
            }
            centre(env[i]);
        }

        // How loud this one speaks: the loud tenth of the recording is "loud"; what is 30 dB below is silence.
        std::vector<f32> sorted = db;
        std::ranges::sort(sorted);
        const f32 loud = sorted[static_cast<usize>(static_cast<f32>(n - 1) * 0.92f)];
        if (loud < -65.0f) { out.frames.resize(n); return out; }
        std::vector<f32> voiced(n), hiss(n);
        for (usize i = 0; i < n; ++i)
        {
            hiss[i]   = step(0.55f, 1.3f, high[i]) * step(loud - 42.0f, loud - 26.0f, db[i]);
            voiced[i] = step(loud - 28.0f, loud - 13.0f, db[i]) * (1.0f - hiss[i]);
        }

        // Which throat: the one whose vowels are found most clearly.
        const auto score = [&](usize i, u32 s, u32 v) { const Envelope& t = tables.vowels[s * kVowelCount + v]; f32 c = 0.0f; for (u32 p = 0; p < kPoints; ++p) c += env[i][p] * t[p]; return c; };
        u32 throat = 2;
        f32 best = -1e9f;
        for (u32 s = 0; s < kScales; ++s)
        {
            f32 sum = 0.0f;
            for (usize i = 0; i < n; ++i)
                if (voiced[i] > 0.7f) { f32 most = -1.0f; for (u32 v = 0; v < kVowelCount; ++v) most = (std::max)(most, score(i, s, v)); sum += most; }
            if (sum > best) { best = sum; throat = s; }
        }

        std::vector<f32> open(n), wide(n), round(n), press(n), teeth(n), stress(n);
        for (usize i = 0; i < n; ++i)
        {
            f32 all = 1e-9f, o = 0.0f, d = 0.0f, r = 0.0f;
            for (u32 v = 0; v < kVowelCount; ++v)
            {
                const f32 k = std::exp((score(i, throat, v) - 1.0f) * 24.0f);
                all += k; o += k * kVowels[v].open; d += k * kVowels[v].wide; r += k * kVowels[v].round;
            }
            const f32 force = 0.75f + 0.45f * step(loud - 14.0f, loud + 3.0f, db[i]);
            const f32 clear = step(loud - 19.0f, loud - 7.0f, db[i]);  // behind closed lips every voice sounds like "oo"
            open[i]  = voiced[i] * o / all * force + hiss[i] * 0.08f;
            wide[i]  = voiced[i] * d / all + hiss[i] * 0.25f;
            round[i] = voiced[i] * clear * r / all;
            teeth[i] = hiss[i];
            stress[i] = db[i];
        }

        // Closed lips: a short gap in the voice, after which it does not start with a hiss (t, k do).
        const i32 count_ = static_cast<i32>(n);
        for (i32 i = 0; i < count_; ++i)
        {
            f32 before = -200.0f, after = -200.0f;
            for (i32 k = 1; k <= 7; ++k)
            {
                if (i - k >= 0) before = (std::max)(before, db[static_cast<usize>(i - k)]);
                if (i + k < count_) after = (std::max)(after, db[static_cast<usize>(i + k)]);
            }
            const f32 gap = (std::min)(before, after) - db[static_cast<usize>(i)];
            f32 sharp = 0.0f;
            for (i32 k = 0; k <= 3; ++k) if (i + k < count_) sharp = (std::max)(sharp, high[static_cast<usize>(i + k)] * step(loud - 45.0f, loud - 30.0f, db[static_cast<usize>(i + k)]));
            press[static_cast<usize>(i)] = step(6.0f, 14.0f, gap) * (1.0f - step(0.35f, 0.8f, sharp)) * step(loud - 24.0f, loud - 12.0f, (std::min)(before, after));
        }

        smooth(open, 1.3f); smooth(wide, 1.7f); smooth(round, 1.9f); smooth(press, 0.7f); smooth(teeth, 0.9f);
        // Stress: louder than the half second around it, slowly.
        for (f32& v : stress) v = (std::max)(v, loud - 30.0f);
        std::vector<f32> around = stress;
        smooth(stress, 3.0f);
        smooth(around, 22.0f);
        out.frames.resize(n);
        constexpr usize kLead = 2;  // a mouth is there before the sound: 40 ms
        for (usize i = 0; i < n; ++i)
        {
            const usize k = (std::min)(i + kLead, n - 1);
            const f32 shut = (std::min)(press[k] * 1.25f, 1.0f);
            out.frames[i] = { byteOf(open[k] * (1.0f - shut)), byteOf(wide[k] * (1.0f - 0.5f * shut)), byteOf(round[k] * (1.0f - shut)), byteOf(shut), byteOf(teeth[k]),
                              byteOf(step(3.0f, 9.0f, stress[i] - around[i]) * step(loud - 14.0f, loud - 4.0f, stress[i])) };
        }
        return out;
    }

    VoiceShapes voiceOfText(std::string_view text)
    {
        VoiceShapes out;
        f32 rest = 0.0f;  // what the frames before have taken too much or too little
        const auto put = [&](f32 seconds, VoiceFrame f) {
            rest += seconds * kVoiceRate;
            for (; rest >= 0.5f; rest -= 1.0f) out.frames.push_back(f);
        };
        const auto at = [&](f32 open, f32 wide, f32 round, f32 press, f32 teeth, f32 stress) { return VoiceFrame{ byteOf(open), byteOf(wide), byteOf(round), byteOf(press), byteOf(teeth), byteOf(stress) }; };
        bool fresh = true;  // no vowel of this word yet
        for (usize i = 0; i < text.size() && out.frames.size() < static_cast<usize>(60.0f * kVoiceRate);)
        {
            u32 c = static_cast<u8>(text[i]);
            const u32 more = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
            if (more) c &= 0x3Fu >> more;
            for (u32 k = 1; k <= more && i + k < text.size(); ++k) c = c << 6 | (static_cast<u8>(text[i + k]) & 0x3Fu);
            i += more + 1;
            if (c < 0x80) c = static_cast<u32>(std::tolower(static_cast<int>(c)));
            else if (c >= 0xC0 && c < 0xDF) c += 0x20;
            const bool letter = c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
            if (!letter)
            {
                put(c == '.' || c == '!' || c == '?' ? 0.42f : c == ',' || c == ';' || c == ':' ? 0.22f : c == '\'' ? 0.0f : 0.04f, {});
                fresh = true;
                continue;
            }
            const f32 hard = fresh ? 0.6f : 0.0f;
            const auto vowel = [&](f32 open, f32 wide, f32 round) { put(0.10f, at(open, wide, round, 0, 0, hard)); fresh = false; };
            switch (c)
            {
            case 'a': case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE5: vowel(0.75f, 0.15f, 0.0f); break;
            case 'e': case 0xE4: case 0xE6: case 0xE8: case 0xE9: case 0xEA: case 0xEB: vowel(0.42f, 0.45f, 0.0f); break;
            case 'i': case 'y': case 0xEC: case 0xED: case 0xEE: case 0xEF: case 0xFD: vowel(0.20f, 0.80f, 0.0f); break;
            case 'o': case 0xF2: case 0xF3: case 0xF4: case 0xF5: vowel(0.50f, 0.0f, 0.65f); break;
            case 'u': case 0xF6: case 0xF8: case 0xF9: case 0xFA: case 0xFB: case 0xFC: vowel(0.22f, 0.0f, 0.95f); break;
            case 'b': case 'm': case 'p': put(0.075f, at(0, 0, 0, 1, 0, 0)); break;
            case 'f': case 'v': case 'w': put(0.06f, at(0.06f, 0.1f, c == 'w' ? 0.8f : 0.0f, c == 'w' ? 0.0f : 0.55f, 0.2f, 0)); break;
            case 's': case 'z': case 'c': case 'x': case 0xDF: case 0xE7: put(0.06f, at(0.08f, 0.3f, 0, 0, 0.8f, 0)); break;
            case 'h': break;
            default:
                if (c >= '0' && c <= '9') { vowel(0.5f, 0.3f, 0.1f); fresh = true; }
                else if (c < 0x370) put(0.05f, at(0.16f, 0.22f, 0, 0, 0.1f, 0));
                else  // another script: a syllable by the letter, always the same one for it
                {
                    const u32 h = c * 2654435761u;
                    if (c < 0x2E80 && (h >> 30) != 0) { put(0.055f, at(0.18f, 0.2f, 0, (h >> 28 & 3) == 0 ? 0.9f : 0.0f, 0, 0)); break; }  // letters, not syllables: some are consonants
                    if ((h >> 28 & 3) == 0) put(0.05f, at(0, 0, 0, 1, 0, 0));
                    constexpr f32 kKinds[5][3] = { { 0.75f, 0.15f, 0 }, { 0.42f, 0.45f, 0 }, { 0.2f, 0.8f, 0 }, { 0.5f, 0, 0.65f }, { 0.22f, 0, 0.95f } };
                    const f32* k = kKinds[(h >> 16) % 5];
                    vowel(k[0], k[1], k[2]);
                }
            }
        }
        // One sound goes over into the next.
        const usize n = out.frames.size();
        for (u8 VoiceFrame::* m : { &VoiceFrame::open, &VoiceFrame::wide, &VoiceFrame::round, &VoiceFrame::press, &VoiceFrame::teeth, &VoiceFrame::stress })
        {
            std::vector<f32> v(n);
            for (usize i = 0; i < n; ++i) v[i] = static_cast<f32>(out.frames[i].*m) / 255.0f;
            smooth(v, m == &VoiceFrame::press || m == &VoiceFrame::teeth ? 0.8f : 1.5f);
            for (usize i = 0; i < n; ++i) out.frames[i].*m = byteOf(v[i]);
        }
        return out;
    }

    std::string checkVoice()
    {
        // Sounds made from known throats: a buzz through the resonances of a vowel.
        const auto make = [](std::vector<i16>& out, u32 rate, u32 channels, const Vowel& v, f32 throat, f32 pitch, f32 seconds, f32 level) {
            const f32 f[4] = { v.f1 * throat, v.f2 * throat, v.f3 * throat, 3500.0f * throat }, b[4] = { 70, 90, 140, 220 };
            f32 y1[4]{}, y2[4]{}, phase = 0.0f, slope = 0.0f;
            const u32 n = static_cast<u32>(seconds * static_cast<f32>(rate));
            std::vector<f32> s(n);
            f32 most = 1e-9f;
            for (u32 i = 0; i < n; ++i)
            {
                phase += pitch * (1.0f + 0.03f * std::sin(static_cast<f32>(i) * 30.0f / static_cast<f32>(rate))) / static_cast<f32>(rate);
                f32 x = 0.0f;
                if (phase >= 1.0f) { phase -= 1.0f; x = 1.0f; }
                slope = slope * (1.0f - 900.0f / static_cast<f32>(rate)) + x;
                x = slope;
                for (u32 k = 0; k < 4; ++k)
                {
                    const f32 r = std::exp(-0.5f * kPi2 * b[k] / static_cast<f32>(rate)), c = 2.0f * r * std::cos(kPi2 * f[k] / static_cast<f32>(rate));
                    const f32 y = (1.0f - c + r * r) * x + c * y1[k] - r * r * y2[k];
                    y2[k] = y1[k]; y1[k] = y; x = y;
                }
                s[i] = x;
                most = (std::max)(most, std::abs(x));
            }
            for (u32 i = 0; i < n; ++i)
            {
                const f32 edge = (std::min)({ 1.0f, static_cast<f32>(i) / static_cast<f32>(rate) / 0.012f, static_cast<f32>(n - i) / static_cast<f32>(rate) / 0.012f });
                for (u32 c = 0; c < channels; ++c) out.push_back(static_cast<i16>(s[i] / most * edge * level * 32767.0f));
            }
        };
        const auto quiet = [](std::vector<i16>& out, u32 rate, u32 channels, f32 seconds, f32 noise) {
            u32 seed = 7;
            f32 last = 0.0f;
            for (u32 i = 0; i < static_cast<u32>(seconds * static_cast<f32>(rate)); ++i)
            {
                seed = seed * 1664525u + 1013904223u;
                const f32 x = static_cast<f32>(seed >> 8) / 8388608.0f - 1.0f;
                for (u32 c = 0; c < channels; ++c) out.push_back(static_cast<i16>((x - last) * 0.5f * noise * 32767.0f));
                last = x;
            }
        };
        struct Speaker { f32 throat, pitch, level; u32 rate, channels; };
        for (const Speaker& s : { Speaker{ 0.95f, 110, 0.5f, 48000, 1 }, Speaker{ 1.15f, 210, 0.05f, 22050, 2 }, Speaker{ 1.05f, 150, 0.9f, 44100, 1 } })
        {
            // silence, "ah", closed, "ee", closed, "oo", hiss, silence: each 0.3 s, closed 0.08 s
            std::vector<i16> sound;
            const auto now = [&] { return static_cast<f32>(sound.size() / s.channels) / static_cast<f32>(s.rate); };
            quiet(sound, s.rate, s.channels, 0.3f, 0.0f);
            const f32 ah = now(); make(sound, s.rate, s.channels, kVowels[4], s.throat, s.pitch, 0.3f, s.level);
            const f32 shut = now(); quiet(sound, s.rate, s.channels, 0.08f, 0.0f);
            const f32 ee = now(); make(sound, s.rate, s.channels, kVowels[0], s.throat, s.pitch, 0.3f, s.level);
            quiet(sound, s.rate, s.channels, 0.08f, 0.0f);
            const f32 oo = now(); make(sound, s.rate, s.channels, kVowels[7], s.throat, s.pitch, 0.3f, s.level);
            const f32 hiss = now(); quiet(sound, s.rate, s.channels, 0.3f, s.level * 0.5f);
            const f32 end = now(); quiet(sound, s.rate, s.channels, 0.3f, 0.0f);
            const VoiceShapes v = readVoice(sound.data(), sound.size() / s.channels, s.channels, s.rate);
            const MouthNow a = v.at(ah + 0.12f), p = v.at(shut + 0.01f), e = v.at(ee + 0.12f), o = v.at(oo + 0.12f), h = v.at(hiss + 0.12f), none = v.at(end + 0.2f);
            if (std::abs(v.seconds() - now()) > 0.04f) return "the frames of a voice do not last as long as it does";
            if (a.open < 0.6f || a.press > 0.1f || a.teeth > 0.1f) return "\"ah\" does not open the mouth";
            if (e.wide < 0.6f || e.open > 0.35f || e.round > 0.2f) return "\"ee\" is not wide";
            if (o.round < 0.6f || o.open > 0.35f || o.wide > 0.2f) return "\"oo\" is not round";
            if (p.press < 0.7f || p.open > 0.3f) return "a gap between two vowels does not close the lips";
            if (h.teeth < 0.7f || h.open > 0.2f) return "a hiss does not show teeth";
            if (none.open + none.wide + none.round + none.press + none.teeth > 0.02f || v.at(-1.0f).open + v.at(99.0f).open > 0.0f) return "silence moves the mouth";
        }
        const VoiceShapes t = voiceOfText("Pa, su.");
        if (t.at(0.03f).press < 0.4f || t.at(0.14f).open < 0.4f || t.at(0.30f).open > 0.1f || t.seconds() < 0.8f || t.seconds() > 1.2f) return "written text gives a wrong mouth";
        if (voiceOfText("\xE4\xBD\xA0\xE5\xA5\xBD").frames.size() < 8 || !voiceOfText("").frames.empty()) return "text in another script gives no mouth";
        return {};
    }
}
