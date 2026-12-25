#include <Acheron/World/LightPattern.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Components.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>

namespace acheron::world
{
    namespace
    {
        constexpr f32 kPiF = 3.14159265358979f, kDegrees = 180.0f / kPiF;

        // Row of the texture: sqrt(angle / pi), so that narrow beams keep their shape.
        f32 awayOfRow(f32 row) { const f32 t = row / static_cast<f32>(LightProfile::kAway); return t * t * kPiF; }

        struct Reader
        {
            std::string_view text;
            usize at{ 0 };
            std::string_view line()
            {
                const usize end = (std::min)(text.find('\n', at), text.size());
                std::string_view l = text.substr(at, end - at);
                at = (std::min)(end + 1, text.size());
                while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.remove_suffix(1);
                return l;
            }
            bool number(f32& out)
            {
                while (at < text.size() && (static_cast<u8>(text[at]) <= ' ' || text[at] == ',')) ++at;
                if (at < text.size() && text[at] == '+') ++at;
                const auto r = std::from_chars(text.data() + at, text.data() + text.size(), out);
                if (r.ec != std::errc{} || !std::isfinite(out)) return false;
                at = static_cast<usize>(r.ptr - text.data());
                return true;
            }
        };

        // Place of `v` in rising numbers: between i and i + 1, or outside.
        bool placeOf(const std::vector<f32>& list, f32 v, usize& i, f32& share)
        {
            constexpr f32 kSlack = 0.01f;
            if (v < list.front() - kSlack || v > list.back() + kSlack) return false;
            i = static_cast<usize>(std::upper_bound(list.begin(), list.end(), v) - list.begin());
            i = i > 0 ? i - 1 : 0;
            if (i + 1 >= list.size()) { i = list.size() - 1; share = 0.0f; return true; }
            share = std::clamp((v - list[i]) / (std::max)(list[i + 1] - list[i], 1e-6f), 0.0f, 1.0f);
            return true;
        }
    }

    bool isLightProfile(std::string_view path)
    {
        if (path.size() < 4) return false;
        const std::string_view e = path.substr(path.size() - 4);
        return e[0] == '.' && (e[1] | 32) == 'i' && (e[2] | 32) == 'e' && (e[3] | 32) == 's';
    }

    bool readLightProfile(std::string_view text, LightProfile& out, std::string& error)
    {
        out = {};
        Reader r{ text };
        std::string_view tilt;
        bool found = false;
        while (r.at < text.size() && !found) { tilt = r.line(); found = tilt.starts_with("TILT="); }
        if (!found) { error = "no line that starts with TILT="; return false; }
        f32 v = 0.0f;
        if (tilt == "TILT=INCLUDE")  // how the lamp dims when it is turned: not used
        {
            f32 pairs = 0.0f;
            if (!r.number(v) || !r.number(pairs) || pairs < 0.0f || pairs > 1000.0f) { error = "the tilt table cannot be read"; return false; }
            for (i32 i = 0; i < static_cast<i32>(pairs) * 2; ++i) if (!r.number(v)) { error = "the tilt table is too short"; return false; }
        }
        f32 head[13]{};  // lamps, lumens each, factor, angles away, angles around, type, units, width, length, height, ballast, -, watts
        for (f32& h : head) if (!r.number(h)) { error = "the numbers after TILT are not complete"; return false; }
        if (!(head[3] >= 1.0f && head[3] <= 4096.0f) || !(head[4] >= 1.0f && head[4] <= 4096.0f)) { error = "too many or too few angles"; return false; }
        std::vector<f32> away(static_cast<usize>(head[3])), around(static_cast<usize>(head[4]));
        for (std::vector<f32>* list : { &away, &around })
        {
            for (f32& a : *list) if (!r.number(a)) { error = "the angles are not complete"; return false; }
            for (usize i = 1; i < list->size(); ++i) if ((*list)[i] <= (*list)[i - 1]) { error = "the angles do not rise"; return false; }
        }
        std::vector<f32> candela(away.size() * around.size());
        for (f32& c : candela)
        {
            if (!r.number(c)) { error = std::format("only {} of {} candela values", static_cast<usize>(&c - candela.data()), candela.size()); return false; }
            c = (std::max)(c, 0.0f);
        }
        const f32 factor = (head[2] > 0.0f ? head[2] : 1.0f) * (head[10] > 0.0f ? head[10] : 1.0f);
        const i32 type = static_cast<i32>(head[5]);

        const auto value = [&](f32 a, f32 b) {  // degrees, as in the file
            usize i = 0, j = 0;
            f32 s = 0.0f, t = 0.0f;
            if (!placeOf(away, a, i, s) || !placeOf(around, b, j, t)) return 0.0f;
            const usize i1 = (std::min)(i + 1, away.size() - 1), j1 = (std::min)(j + 1, around.size() - 1), n = away.size();
            return std::lerp(std::lerp(candela[j * n + i], candela[j * n + i1], s), std::lerp(candela[j1 * n + i], candela[j1 * n + i1], s), t);
        };
        const f32 first = around.front(), last = around.back();
        const auto lookup = [&](f32 theta, f32 phi) {
            if (type != 2 && type != 3)  // C: away from straight down, and around
            {
                f32 b = phi * kDegrees;
                if (b < 0.0f) b += 360.0f;
                if (around.size() == 1) b = first;
                else if (first >= 89.9f && last <= 270.1f) b = b < 90.0f ? 180.0f - b : b > 270.0f ? 540.0f - b : b;  // both halves alike, measured on one side
                else if (last <= 90.1f) { b = std::fmod(b, 180.0f); if (b > 90.0f) b = 180.0f - b; }
                else if (last <= 180.1f) { if (b > 180.0f) b = 360.0f - b; }
                else if (b > last) b = first + 360.0f <= last + 0.01f ? b - 360.0f : last;  // 0 .. 350: the gap is as the last one
                return value(theta * kDegrees, b);
            }
            // A and B (flood lights, cars): height and side seen from the way the beam goes; B has its axis lying, A standing.
            const Vec3 d{ std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi), std::cos(theta) };
            f32 a = 0.0f, b = 0.0f;
            if (type == 2) { a = std::atan2(d.y, d.z) * kDegrees; b = std::asin(std::clamp(d.x, -1.0f, 1.0f)) * kDegrees; }
            else { a = std::asin(std::clamp(d.y, -1.0f, 1.0f)) * kDegrees; b = std::atan2(d.x, d.z) * kDegrees; }
            if (around.size() == 1) b = first;
            else if (first > -0.01f) b = std::abs(b);
            if (away.front() > -0.01f) a = std::abs(a);
            return value(a, b);
        };

        out.values.resize(usize{ LightProfile::kAround } * LightProfile::kAway);
        f64 sum = 0.0;
        for (u32 y = 0; y < LightProfile::kAway; ++y)
        {
            const f32 theta = awayOfRow(static_cast<f32>(y) + 0.5f);
            const f64 ring = std::cos(static_cast<f64>(awayOfRow(static_cast<f32>(y)))) - std::cos(static_cast<f64>(awayOfRow(static_cast<f32>(y + 1))));
            for (u32 x = 0; x < LightProfile::kAround; ++x)
            {
                const f32 c = lookup(theta, static_cast<f32>(x) * (2.0f * kPiF / LightProfile::kAround)) * factor;
                out.values[y * LightProfile::kAround + x] = c;
                out.candela = (std::max)(out.candela, c);
                sum += c * ring * (2.0 * kPiF / LightProfile::kAround);
            }
        }
        if (!(out.candela > 0.0f)) { error = "it gives no light"; return false; }
        out.lumens = static_cast<f32>(sum);
        for (f32& c : out.values) c /= out.candela;
        return true;
    }

    f32 LightProfile::at(f32 away, f32 around) const
    {
        if (values.empty()) return 0.0f;
        const f32 row = std::clamp(std::sqrt((std::max)(away, 0.0f) / kPiF) * kAway - 0.5f, 0.0f, kAway - 1.0f);
        f32 col = around / (2.0f * kPiF) * kAround;
        col -= std::floor(col / kAround) * kAround;
        const u32 y0 = static_cast<u32>(row), y1 = (std::min)(y0 + 1, kAway - 1), x0 = static_cast<u32>(col) % kAround, x1 = (x0 + 1) % kAround;
        const f32 s = col - std::floor(col), t = row - static_cast<f32>(y0);
        return std::lerp(std::lerp(values[y0 * kAround + x0], values[y0 * kAround + x1], s), std::lerp(values[y1 * kAround + x0], values[y1 * kAround + x1], s), t);
    }

    std::string lightProfileText(const content::AssetDatabase& assets, const std::string& path)
    {
        std::error_code ec;
        std::ifstream f(std::filesystem::exists(path, ec) ? path : assets.contentRoot() + path, std::ios::binary);
        return f ? std::string{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() } : std::string{};
    }

    u64 addLightProfile(content::AssetDatabase& assets, const std::string& path, std::string_view text)
    {
        LightProfile p;
        std::string error;
        if (!readLightProfile(text, p, error)) { ACH_LOG_WARN("Lights", "Profile '{}': {}.", path, error); return 0; }
        std::vector<u8> rgba(p.values.size() * 4, 255);
        for (usize i = 0; i < p.values.size(); ++i)
        {
            const f32 v = p.values[i], s = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;  // sRGB: fine steps where it is dark
            rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = static_cast<u8>(std::clamp(s, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
        ACH_LOG_INFO("Lights", "Profile '{}': {:.0f} candela at most, {:.0f} lumens.", path, p.candela, p.lumens);
        return assets.addTextureUncooked(path, std::format("{} ({:.0f} cd)", std::filesystem::path(path).stem().string(), p.candela), rgba.data(), LightProfile::kAround, LightProfile::kAway, true);
    }

    u64 loadLightProfile(content::AssetDatabase& assets, const std::string& path)
    {
        const std::string text = lightProfileText(assets, path);
        return text.empty() ? 0 : addLightProfile(assets, path, text);
    }

    u32 scanLights(content::AssetDatabase& assets)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        std::vector<std::string> files;
        for (auto it = fs::recursive_directory_iterator(assets.contentRoot() + std::string(kLightFolder), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            if (std::string f = it->path().generic_string().substr(assets.contentRoot().size()); f.ends_with(".png") || f.ends_with(".jpg") || f.ends_with(".tga") || isLightProfile(f)) files.push_back(std::move(f));
        std::ranges::sort(files);
        u32 n = 0;
        for (const std::string& f : files) n += assets.resolve(f, reflect::AssetKind::Texture) != 0;
        return n;
    }

    // ---- brightness over time ------------------------------------------------------------------------------------------------
    namespace
    {
        f32 random01(u64 n) noexcept
        {
            n ^= n >> 30; n *= 0xbf58476d1ce4e5b9ull;
            n ^= n >> 27; n *= 0x94d049bb133111ebull;
            return static_cast<f32>((n ^ (n >> 31)) >> 40) * (1.0f / 16777216.0f);
        }
        f32 smooth(f64 t, u64 key) noexcept  // -1 .. 1, a new value each second, no edges
        {
            const f64 whole = std::floor(t);
            const f32 s = static_cast<f32>(t - whole), u = s * s * (3.0f - 2.0f * s);
            const u64 n = static_cast<u64>(static_cast<i64>(whole));
            return std::lerp(random01(key + n * 0x9E3779B97F4A7C15ull), random01(key + (n + 1) * 0x9E3779B97F4A7C15ull), u) * 2.0f - 1.0f;
        }

        // "0 1, 0.4 0.2, 1 1": seconds and how bright, in straight lines, over and over.
        f32 ownCurve(std::string_view text, f64 seconds)
        {
            const auto next = [&text](f32& out) {
                while (!text.empty() && (static_cast<u8>(text.front()) <= ' ' || text.front() == ',' || text.front() == ';')) text.remove_prefix(1);
                const auto r = std::from_chars(text.data(), text.data() + text.size(), out);
                if (r.ec != std::errc{}) return false;
                text.remove_prefix(static_cast<usize>(r.ptr - text.data()));
                return true;
            };
            const std::string_view all = text;
            f32 t = 0.0f, v = 1.0f, end = 0.0f;
            while (next(t) && next(v)) end = (std::max)(end, t);
            if (!(end > 0.0f)) return v;
            const f32 now = static_cast<f32>(seconds - std::floor(seconds / end) * end);
            text = all;
            f32 t0 = 0.0f, v0 = 0.0f;
            bool first = true;
            while (next(t) && next(v))
            {
                if (now < t) return first ? v : std::lerp(v0, v, (now - t0) / (std::max)(t - t0, 1e-5f));
                t0 = t;
                v0 = v;
                first = false;
            }
            return v0;
        }
    }

    f32 lightLife(const LightComponent& l, f64 seconds, u64 key)
    {
        if (l.life == LightLife::Steady) return 1.0f;
        if (l.together) key = 0x51ed270b9f3cull;
        const f64 t = seconds * static_cast<f64>(l.lifeSpeed) + (l.together ? 0.0 : static_cast<f64>(random01(key ^ 0x77)) * 64.0);
        const f32 amount = std::clamp(l.lifeAmount, 0.0f, 1.0f);
        switch (l.life)
        {
            case LightLife::Flame:  // slow breath, quick licking, and now and then a gust
            {
                const f32 gust = (std::max)(smooth(t * 0.7, key + 3) - 0.35f, 0.0f) * 1.5f;
                const f32 lick = 0.45f * smooth(t * 3.1, key) + 0.35f * smooth(t * 8.3, key + 1) + 0.2f * smooth(t * 15.7, key + 2);
                return (std::max)(1.0f + amount * (lick * (0.35f + 0.65f * gust) - 0.3f * gust), 0.0f);
            }
            case LightLife::Pulse: return 1.0f - amount * (0.5f - 0.5f * std::cos(static_cast<f32>(t - std::floor(t)) * 2.0f * kPiF));
            case LightLife::Faulty:  // on for a while, then a few starts
            {
                const f64 slot = std::floor(t * 0.5);
                const u64 n = key + static_cast<u64>(static_cast<i64>(slot)) * 0x9E3779B97F4A7C15ull;
                const f32 at = static_cast<f32>(t * 0.5 - slot), from = random01(n) * 0.6f, len = 0.08f + 0.3f * random01(n + 1);
                if (random01(n + 2) > 0.65f || at < from || at > from + len) return 1.0f;
                return random01(key + 5 + static_cast<u64>(static_cast<i64>(std::floor(t * 17.0))) * 0x2545F4914F6CDD1Dull) < 0.55f ? 1.0f - amount : 1.0f;
            }
            case LightLife::Own: return (std::max)(1.0f + amount * (ownCurve(l.lifeCurve, t) - 1.0f), 0.0f);
            default: return 1.0f;
        }
    }

    Vec3 lightSway(const LightComponent& l, f64 seconds, u64 key)
    {
        if (l.sway <= 0.0f || l.life == LightLife::Steady) return {};
        const f64 t = seconds * static_cast<f64>(l.lifeSpeed) * 2.6;
        return Vec3{ smooth(t, key + 11), 0.6f * smooth(t, key + 12), smooth(t, key + 13) } * l.sway;
    }

    // ---- self-test -----------------------------------------------------------------------------------------------------------
    std::string checkLightPatterns(content::AssetDatabase& assets)
    {
        const auto close = [](f32 a, f32 b, f32 e) { return std::abs(a - b) <= e; };
        LightProfile p;
        std::string error;
        {   // The same everywhere: 100 cd in all directions = 400 pi lumens. Lamp factor and ballast count, the tilt table does not.
            const char* all = "IESNA:LM-63-2002\r\n[TEST] a\r\nTILT=INCLUDE\r\n1\r\n2\r\n0 90\r\n1.0 0.5\r\n1 -1 2 3 1 1 2 0 0 0\r\n0.5 1 60\r\n0 90 180\r\n0\r\n100 100 100\r\n";
            if (!readLightProfile(all, p, error)) return "even light: " + error;
            if (!close(p.candela, 100.0f, 0.01f) || !close(p.lumens, 400.0f * kPiF, 2.0f) || !close(p.at(2.0f, 1.0f), 1.0f, 1e-4f)) return "even light has other numbers";
        }
        {   // A cosine downwards, nothing above: pi lumens for each candela. One quarter measured, brighter along x than along y.
            std::string t = "TILT=NONE\n1 1000 1 19 3 1 2 0 0 0\n1 1 10\n";
            for (i32 a = 0; a <= 90; a += 5) t += std::format("{} ", a);
            t += "\n0 45 90\n";
            for (const f32 side : { 1.0f, 0.75f, 0.5f })
                for (i32 a = 0; a <= 90; a += 5) t += std::format("{:.3f}{}", 200.0f * std::cos(static_cast<f32>(a) / kDegrees) * (a == 0 ? 1.0f : side), a % 25 == 20 ? "\n" : " ");
            if (!readLightProfile(t, p, error)) return "quarter: " + error;
            const f32 a = 40.0f / kDegrees, c = std::cos(a);
            for (const f32 turn : { 0.0f, kPiF }) if (!close(p.at(a, turn), c, 0.01f)) return "quarter: along x";
            for (const f32 turn : { 0.5f * kPiF, 1.5f * kPiF }) if (!close(p.at(a, turn), 0.5f * c, 0.01f)) return "quarter: along y";
            for (const f32 turn : { 0.25f, 0.75f, 1.25f, 1.75f }) if (!close(p.at(a, turn * kPiF), 0.75f * c, 0.01f)) return "quarter: between";
            if (p.at(1.7f, 0.0f) != 0.0f) return "quarter: light above";
            if (!close(p.lumens / (200.0f * kPiF * 0.75f), 1.0f, 0.03f)) return std::format("quarter: {} lumens", p.lumens);
            t.resize(t.size() - 40);
            if (readLightProfile(t, p, error) || error.empty()) return "a file cut off was taken";
        }
        {   // Measured from 90 to 270 degrees: brighter towards -x and the same for y and -y. And a flood light (B): a flat, wide beam.
            if (!readLightProfile("TILT=NONE\n1 1 1 2 3 1 2 0 0 0 1 1 1\n0 90\n90 180 270\n50 50 50 100 50 50", p, error)) return "half: " + error;
            if (!close(p.at(1.5f, kPiF), 0.977f, 0.03f) || p.at(1.5f, 0.0f) < 0.9f) return "half: not alike on both sides";
            if (!readLightProfile("TILT=NONE\n1 1 1 3 3 2 2 0 0 0 1 1 1\n-10 0 10\n-40 0 40\n0 10 0 0 100 0 0 10 0", p, error)) return "flood: " + error;
            if (p.at(0.3f, 0.0f) < 0.4f || p.at(0.3f, 0.5f * kPiF) > 0.01f || p.at(0.02f, 0.0f) < 0.85f) return "flood: the beam lies wrong";
        }
        for (const char* bad : { "", "TILT=NONE", "TILT=NONE\n1 1 1 0 1 1 2 0 0 0 1 1 1", "TILT=NONE\n1 1 1 1e9 1e9 1 2 0 0 0 1 1 1", "TILT=NONE\n1 1 1 2 1 1 2 0 0 0 1 1 1\n5 1\n0\n1 1", "TILT=NONE\n1 1 1 2 1 1 2 0 0 0 1 1 1\n0 90\n0\n0 0",
                                 "TILT=INCLUDE\n1 99999", "TILT=NONE\n1 nan 1" })
            if (error.clear(); readLightProfile(bad, p, error) || error.empty()) return std::format("a wrong file was taken: '{}'", bad);

        LightComponent l;
        const auto range = [&](f64 from, f64 to, f32& least, f32& most, f32& middle, f32& jump) {
            least = 1e9f; most = -1e9f; middle = 0.0f; jump = 0.0f;
            f32 before = lightLife(l, from, 42);
            u32 n = 0;
            for (f64 t = from; t < to; t += 1.0 / 60.0, ++n)
            {
                const f32 v = lightLife(l, t, 42);
                least = (std::min)(least, v); most = (std::max)(most, v); middle += v; jump = (std::max)(jump, std::abs(v - before));
                before = v;
            }
            middle /= static_cast<f32>(n);
        };
        f32 least = 0, most = 0, middle = 0, jump = 0;
        if (lightLife(l, 12.3, 7) != 1.0f) return "a steady light changes";
        l.life = LightLife::Flame;
        l.lifeAmount = 0.6f;
        range(0.0, 60.0, least, most, middle, jump);
        if (least < 0.3f || most > 1.6f || most - least < 0.25f || !close(middle, 1.0f, 0.12f) || jump > 0.2f) return std::format("flame: {} .. {}, {} on average, {} a frame", least, most, middle, jump);
        if (lightLife(l, 5.0, 1) == lightLife(l, 5.0, 2) || lightLife(l, 5.0, 1) != lightLife(l, 5.0, 1)) return "flames: every one its own, always the same";
        l.together = true;
        if (lightLife(l, 5.0, 1) != lightLife(l, 5.0, 2)) return "lights together are not together";
        l.life = LightLife::Pulse;
        l.lifeAmount = 1.0f;
        if (!close(lightLife(l, 0.0, 1), 1.0f, 1e-3f) || !close(lightLife(l, 0.5, 1), 0.0f, 1e-3f) || !close(lightLife(l, 1e6 + 0.25, 1), 0.5f, 1e-3f)) return "pulse";
        l.life = LightLife::Faulty;
        range(0.0, 120.0, least, most, middle, jump);
        if (least != 0.0f || most != 1.0f || middle < 0.75f || middle > 0.99f) return std::format("faulty tube: on {} of the time", middle);
        l.life = LightLife::Own;
        l.lifeCurve = "0 1, 1 0; 1.5 0  2 3";
        if (!close(lightLife(l, 0.25, 1), 0.75f, 1e-3f) || !close(lightLife(l, 1.25, 1), 0.0f, 1e-3f) || !close(lightLife(l, 3.75, 1), 1.5f, 1e-3f)) return "own curve";
        for (const char* odd : { "", "x", "1", "0 1", "-1 -1", "0 1, 1" }) if (l.lifeCurve = odd; !std::isfinite(lightLife(l, 3.0, 1))) return "odd curve";
        l.sway = 0.1f;
        for (f64 t = 0; t < 20; t += 0.01) if (lightSway(l, t, 3).length() > 0.18f) return "the flame leaves its place";

        const u64 id = addLightProfile(assets, "selftest://lamp.ies", "TILT=NONE\n1 1 1 2 1 1 2 0 0 0 1 1 1\n0 90\n0\n10 5");
        if (!id || !assets.texture(id) || assets.texture(id)->srv == kInvalidIndex) return "a profile does not become a texture";
        return {};
    }
}
