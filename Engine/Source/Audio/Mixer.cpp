#include <Acheron/Audio/Mixer.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>

namespace acheron::audio
{
    namespace
    {
        constexpr f32 kPi32 = std::numbers::pi_v<f32>;
        f32 approach(f32 from, f32 to, f32 step) { return from < to ? (std::min)(from + step, to) : (std::max)(from - step, to); }

        // Two poles, 12 dB per octave, no ringing. `s` is its memory.
        struct LowPass
        {
            f32 g, k{ 1.4142f }, a1, a2, a3;
            explicit LowPass(f32 hz)
            {
                g  = std::tan(kPi32 * std::clamp(hz, 20.0f, kMixRate * 0.45f) / kMixRate);
                a1 = 1.0f / (1.0f + g * (g + k));
                a2 = g * a1;
                a3 = g * a2;
            }
            f32 operator()(f32 x, Vec2& s) const
            {
                const f32 v3 = x - s.y, v1 = a1 * s.x + a2 * v3, v2 = s.y + a2 * s.x + a3 * v3;
                s.x = 2.0f * v1 - s.x;
                s.y = 2.0f * v2 - s.y;
                return v2;
            }
        };
        bool isOpen(f32 cutoff) { return cutoff >= 18000.0f; }
        f32 towards(f32 from, f32 to) { return std::exp(std::log(from) + (std::log(to) - std::log(from)) * 0.35f); }  // a cutoff, by ear
    }

    struct Mixer::Voice
    {
        VoiceStart s;
        VoiceNow now;                    // where it is on its way to s.now
        std::vector<VoiceFade> fades;    // that wait for their time
        f64 position{ 0.0 };             // frames played; of a stream since its start, of samples in the clip
        f32 fade{ 1.0f }, fadeTo{ 1.0f }, fadeStep{ 0.0f };  // per block
        bool ends{ false }, begun{ false }, over{ false }, heard{ false };
        f32 level{ 0.0f };               // that was mixed last
        f32 last[2][kMixChannels]{};
        f32 lastSend{ 0.0f };
        f32 body{ 0.0f }, push{ 1.0f };  // T26.13: how loud its samples are; what the loudness window makes of it
        Vec2 filter[2]{};
        // for headphones: the far ear hears later and duller
        std::array<f32, 64> past{};
        u32 pastAt{ 0 };
        f32 shadow[2]{};
        f32 side{ 0.0f };
    };

    // Eight delays that feed each other, echoes before them, and a delay before all.
    struct Mixer::Reverb
    {
        static constexpr u32 kLines = 8, kSize = 8192, kPre = 16384;
        static constexpr std::array<u32, kLines> kLength{ 1123, 1361, 1613, 1907, 2221, 2503, 2801, 3203 };
        static constexpr std::array<u32, 4> kSmear{ 142, 107, 379, 277 };
        std::array<std::array<f32, kSize>, kLines> line{};
        std::array<f32, kLines> damp{};
        std::array<std::array<f32, 512>, 4> smear{};
        std::array<f32, kPre> pre{};
        u32 at{ 0 };
        ReverbSetup want, now;
        f32 loud{ 0.0f };                      // of its tail
        std::array<f32, kMixBlock> in{};

        void run(f32 (&left)[kMixBlock], f32 (&right)[kMixBlock])
        {
            const auto to = [](f32& a, f32 b) { a += (b - a) * 0.02f; };
            const ReverbSetup was = now;
            to(now.decay, want.decay); to(now.bright, want.bright); to(now.early, want.early); to(now.volume, want.volume); to(now.delay, want.delay);
            f32 keep[kLines];
            for (u32 l = 0; l < kLines; ++l) keep[l] = std::pow(10.0f, -3.0f * static_cast<f32>(kLength[l]) / (kMixRate * (std::max)(now.decay, 0.05f)));
            const f32 dull = isOpen(now.bright) ? 0.0f : std::exp(-2.0f * kPi32 * std::clamp(now.bright, 200.0f, 20000.0f) / kMixRate);
            const f32 d0 = std::clamp(was.delay, 0.0f, 0.25f) * kMixRate, d1 = std::clamp(now.delay, 0.0f, 0.25f) * kMixRate;
            f32 sum = 0.0f;
            for (u32 i = 0; i < kMixBlock; ++i, ++at)
            {
                const f32 k = static_cast<f32>(i) / kMixBlock;
                pre[at & (kPre - 1)] = in[i];
                const auto echo = [&](f32 back) {
                    const u32 whole = static_cast<u32>(back);
                    const f32 part = back - static_cast<f32>(whole);
                    return pre[(at - whole) & (kPre - 1)] * (1.0f - part) + pre[(at - whole - 1) & (kPre - 1)] * part; };
                const f32 delay = d0 + (d1 - d0) * k;
                const f32 early = now.early;
                f32 l = (echo(delay * 0.5f + 211) * 0.7f + echo(delay * 0.5f + 613) * 0.5f + echo(delay * 0.5f + 1129) * 0.35f) * early;
                f32 r = (echo(delay * 0.5f + 317) * 0.7f + echo(delay * 0.5f + 809) * 0.5f + echo(delay * 0.5f + 1373) * 0.35f) * early;
                f32 x = echo(delay + 1);
                for (u32 s = 0; s < 4; ++s)
                {
                    f32& old = smear[s][(at - kSmear[s]) & 511];
                    const f32 y = old - 0.6f * x;
                    smear[s][at & 511] = x + 0.6f * y;
                    x = y;
                }
                f32 o[kLines], all = 0.0f;
                for (u32 n = 0; n < kLines; ++n)
                {
                    const f32 v = line[n][(at - kLength[n]) & (kSize - 1)];
                    damp[n] = v + (damp[n] - v) * dull;
                    o[n] = damp[n] * keep[n];
                    all += o[n];
                }
                all *= 2.0f / kLines;  // a mirror: nothing gets louder
                for (u32 n = 0; n < kLines; ++n) line[n][at & (kSize - 1)] = o[n] - all + ((n & 1) ? -x : x) * 0.35f;
                l += o[0] + o[2] - o[4] + o[6];
                r += o[1] - o[3] + o[5] + o[7];
                const f32 v = was.volume + (now.volume - was.volume) * k;
                left[i]  = l * v;
                right[i] = r * v;
                sum += l * l + r * r;
            }
            loud = sum / kMixBlock;
        }
    };

    void MixCommands::append(MixCommands&& later)
    {
        if (later.stopAll) *this = {};
        const auto join = [](auto& a, auto& b) { if (a.empty()) a = std::move(b); else a.insert(a.end(), std::make_move_iterator(b.begin()), std::make_move_iterator(b.end())); };
        join(start, later.start);
        join(now, later.now);
        join(fade, later.fade);
        if (later.buses) buses = std::move(later.buses);
        if (later.ducks) ducks = std::move(later.ducks);
        if (later.reverb) reverb = later.reverb;
        if (later.window) window = later.window;
        if (later.headphones) headphones = later.headphones;
        if (later.paused) paused = later.paused;
        stopAll = stopAll || later.stopAll;
    }

    Mixer::Mixer(std::vector<f32> speakers)
        : m_speakers(std::move(speakers)), m_reverb(std::make_unique<Reverb>())
    {
        m_speakers.resize(std::clamp<usize>(m_speakers.size(), 1, kMixChannels));
        for (u32 i = 0; i < m_speakers.size(); ++i) if (!std::isnan(m_speakers[i])) m_ring.emplace_back(m_speakers[i], i);
        std::ranges::sort(m_ring);
        m_buses.push_back(std::make_unique<Bus>());
        m_status.duck.fill(1.0f);
    }
    Mixer::~Mixer() = default;

    void Mixer::apply(MixCommands&& c)
    {
        if (c.stopAll)
        {
            for (auto& v : m_voices) { m_status.ended.push_back(v->s.id); if (v->s.stream) v->s.stream->closed = true; }
            m_voices.clear();
            m_byId.clear();
            for (auto& l : m_reverb->line) l.fill(0.0f);
            m_reverb->pre.fill(0.0f);
        }
        if (c.buses)
        {
            c.buses->resize((std::min<usize>)((std::max<usize>)(c.buses->size(), 1), kMixBuses));
            const usize had = m_buses.size();
            while (m_buses.size() < c.buses->size()) m_buses.push_back(std::make_unique<Bus>());
            m_buses.resize(c.buses->size());
            for (usize i = 0; i < m_buses.size(); ++i)
            {
                m_buses[i]->setup = (*c.buses)[i];
                m_buses[i]->setup.parent = i ? (std::min)(m_buses[i]->setup.parent, static_cast<u32>(i) - 1) : 0;
                if (i >= had || m_clock == 0) { m_buses[i]->volume = m_buses[i]->setup.volume; m_buses[i]->cutoff = m_buses[i]->setup.cutoff; }
            }
            for (usize i = 0; i < m_buses.size(); ++i) if (i >= had || m_clock == 0) m_buses[i]->whole = m_buses[i]->volume * (i ? m_buses[m_buses[i]->setup.parent]->whole : 1.0f);
        }
        if (c.ducks) m_ducks = std::move(*c.ducks);
        if (c.reverb) { m_reverb->want = *c.reverb; if (m_clock == 0) m_reverb->now = *c.reverb; }
        if (c.window) m_window = *c.window;
        if (c.headphones) m_headphones = *c.headphones;
        if (c.paused) m_paused = *c.paused;
        for (VoiceStart& s : c.start)
        {
            if ((!s.samples && !s.stream) || s.frames == 0 || m_byId.contains(s.id)) { m_status.ended.push_back(s.id); continue; }
            auto v = std::make_unique<Voice>();
            v->s   = std::move(s);
            v->now = v->s.now;
            v->position = v->s.stream ? 0.0 : static_cast<f64>(v->s.offset % v->s.frames);
            if (v->s.fadeIn > 0.0f) { v->fade = 0.0f; v->fadeStep = static_cast<f32>(kMixBlock) / (v->s.fadeIn * kMixRate); }
            m_byId[v->s.id] = v.get();
            m_voices.push_back(std::move(v));
        }
        for (auto& [id, now] : c.now) if (const auto it = m_byId.find(id); it != m_byId.end()) it->second->s.now = now;
        for (const VoiceFade& f : c.fade) if (const auto it = m_byId.find(f.id); it != m_byId.end()) it->second->fades.push_back(f);
    }

    void Mixer::gains(const VoiceNow& n, u32 channels, f32 (&out)[2][kMixChannels]) const
    {
        for (auto& row : out) for (f32& g : row) g = 0.0f;
        const u32 count = static_cast<u32>(m_ring.size());
        if (count == 0) return;
        if (count == 1) { for (u32 c = 0; c < channels; ++c) out[c][m_ring[0].second] = 1.0f / static_cast<f32>(channels); return; }
        const u32 left = m_ring[count == 2 ? 0 : [&] { u32 i = 0; for (u32 k = 0; k < count; ++k) if (std::abs(m_ring[k].first + 30.0f) < std::abs(m_ring[i].first + 30.0f)) i = k; return i; }()].second;
        const u32 right = m_ring[count == 2 ? 1 : [&] { u32 i = 0; for (u32 k = 0; k < count; ++k) if (std::abs(m_ring[k].first - 30.0f) < std::abs(m_ring[i].first - 30.0f)) i = k; return i; }()].second;
        if (n.width >= kFlat) { out[0][left] = 1.0f; out[channels - 1][right] = 1.0f; return; }
        const f32 around = std::clamp(n.width, 0.0f, 1.0f), point = 1.0f - around;
        // from all around: stereo stays stereo
        const f32 wide = std::sqrt(around);
        if (channels == 2) { out[0][left] = wide; out[1][right] = wide; }
        else { out[0][left] = out[0][right] = wide * 0.7071f; }
        if (point <= 0.0f) return;
        const f32 sharp = std::sqrt(point) * (channels == 2 ? 0.7071f : 1.0f);
        f32 pan[kMixChannels]{};
        const f32 flat = std::sqrt(n.from.x * n.from.x + n.from.z * n.from.z);
        if (count == 2)
        {
            const f32 a = (std::clamp(n.from.x, -1.0f, 1.0f) * 0.5f + 0.5f) * kPi32 * 0.5f;
            const f32 behind = 1.0f - 0.15f * std::clamp(-n.from.z, 0.0f, 1.0f);
            pan[left]  = std::cos(a) * behind;
            pan[right] = std::sin(a) * behind;
        }
        else
        {
            const f32 angle = std::atan2(n.from.x, n.from.z) * 180.0f / kPi32;
            u32 b = 0;
            while (b < count && m_ring[b].first < angle) ++b;
            const auto [a0, s0] = m_ring[(b + count - 1) % count];
            const auto [a1, s1] = m_ring[b % count];
            f32 span = a1 - a0, in = angle - a0;
            if (span <= 0.0f) span += 360.0f;
            if (in < 0.0f) in += 360.0f;
            const f32 k = std::clamp(in / span, 0.0f, 1.0f) * kPi32 * 0.5f;
            const f32 above = 1.0f - flat;  // straight above: from everywhere
            for (const auto& [angleOf, s] : m_ring) pan[s] = above / std::sqrt(static_cast<f32>(count));
            pan[s0] = std::sqrt(pan[s0] * pan[s0] + flat * std::cos(k) * std::cos(k));
            pan[s1] = std::sqrt(pan[s1] * pan[s1] + flat * std::sin(k) * std::sin(k));
        }
        for (u32 c = 0; c < channels; ++c) for (u32 s = 0; s < kMixChannels; ++s) out[c][s] = std::sqrt(out[c][s] * out[c][s] + sharp * sharp * pan[s] * pan[s]);
    }

    bool Mixer::advance(Voice& v, f32* left, f32* right, bool silent)
    {
        const VoiceStart& s = v.s;
        u32 from = 0;
        if (!v.begun)
        {
            if (s.at > m_clock)
            {
                if (s.at >= m_clock + kMixBlock) { if (!silent) { std::fill_n(left, kMixBlock, 0.0f); if (s.channels == 2) std::fill_n(right, kMixBlock, 0.0f); } return true; }
                from = static_cast<u32>(s.at - m_clock);
            }
            if (s.stream && !silent && !readsItself && s.stream->written() < (std::min<u64>)(4096, s.loop ? 4096 : s.frames - (std::min)(s.offset, s.frames)))
            {
                std::fill_n(left, kMixBlock, 0.0f);
                if (s.channels == 2) std::fill_n(right, kMixBlock, 0.0f);
                return true;  // it has not been read yet
            }
            v.begun = true;
        }
        const f64 rate = static_cast<f64>(s.rate) / kMixRate;
        const f64 step0 = rate * v.now.pitch, step1 = rate * s.now.pitch;
        const u64 end = s.stream ? (s.loop ? ~0ull : s.frames - (std::min)(s.offset, s.frames)) : s.frames;
        if (silent)
        {
            v.position += (step0 + step1) * 0.5 * (kMixBlock - from);
            if (!s.loop) return v.position < static_cast<f64>(end);
            if (!s.stream) v.position = std::fmod(v.position, static_cast<f64>(s.frames));
            return true;
        }
        std::fill_n(left, from, 0.0f);
        if (s.channels == 2) std::fill_n(right, from, 0.0f);
        if (s.stream && readsItself) { s.stream->done(static_cast<u64>((std::max)(v.position - 1.0, 0.0))); s.stream->pump(); }
        const u64 there = s.stream ? s.stream->written() : 0;
        const i16* data = s.stream ? nullptr : s.samples->data();
        const u64 frames = s.frames;
        const auto sample = [&](i64 i, u32 c) -> f32 {
            if (i < 0) { if (!s.loop || s.stream) return 0.0f; i += static_cast<i64>(frames); }
            u64 k = static_cast<u64>(i);
            if (s.stream) return k < there ? static_cast<f32>(s.stream->sample(k, c)) : 0.0f;
            if (k >= frames) { if (!s.loop) return 0.0f; k %= frames; }
            return static_cast<f32>(data[k * s.channels + c]); };
        bool alive = true;
        for (u32 c = 0; c < s.channels; ++c)
        {
            f32* out = c ? right : left;
            f64 at = v.position, step = step0;
            const f64 more = (step1 - step0) / kMixBlock;
            u32 i = from;
            for (; i < kMixBlock; ++i)
            {
                const i64 k = static_cast<i64>(at);
                if (static_cast<u64>(k) >= end) { if (s.loop) { at -= static_cast<f64>(frames); --i; continue; } alive = false; break; }
                if (s.stream && static_cast<u64>(k) + 2 >= there && there < end) { ++m_status.late; break; }
                const f32 t = static_cast<f32>(at - static_cast<f64>(k));
                const f32 a = sample(k - 1, c), b = sample(k, c), d = sample(k + 1, c), e = sample(k + 2, c);
                const f32 c1 = 0.5f * (d - a), c2 = a - 2.5f * b + 2.0f * d - 0.5f * e, c3 = 0.5f * (e - a) + 1.5f * (b - d);
                out[i] = (((c3 * t + c2) * t + c1) * t + b) * (1.0f / 32768.0f);
                at += step;
                step += more;
            }
            std::fill_n(out + i, kMixBlock - i, 0.0f);
            if (c + 1 == s.channels) v.position = at;
        }
        if (s.stream) s.stream->done(static_cast<u64>((std::max)(v.position - 1.0, 0.0)));
        return alive;
    }

    // T26.13. Speakers have a small range, the world a large one: a window as wide as that of the speakers moves up with the loudest sound (the
    // idea of "high dynamic range audio", Anders Clerwall and others for Battlefield, GDC 2009). How loud a voice is: its samples
    // times its volumes, without what the player chose for everything.
    void Mixer::windowed()
    {
        constexpr f32 kSeconds = static_cast<f32>(kMixBlock) / kMixRate, kSilence = -72.0f;
        const auto in = [&](const Voice& v) { return m_buses[(std::min<usize>)(v.s.bus, m_buses.size() - 1)]->setup.window; };
        const f32 whole = (std::max)(m_buses[0]->whole, 1e-4f);
        const auto loudness = [&](const Voice& v) { return toDb(v.body * v.s.now.volume * v.fade * m_buses[(std::min<usize>)(v.s.bus, m_buses.size() - 1)]->whole / whole); };
        f32 top = -80.0f;
        if (m_window.on) for (const Voice* v : m_heard) if (in(*v)) top = (std::max)(top, loudness(*v));
        m_loudest = (std::max)(top, m_loudest - m_window.recover * kSeconds);
        const f32 lower = m_window.on ? (std::max)(m_loudest - m_window.loudest, 0.0f) : 0.0f;
        std::erase_if(m_heard, [&](Voice* p) {
            Voice& v = *p;
            v.push = 1.0f;
            if (lower <= 0.0f || !in(v)) return false;
            const f32 loud = v.body > 0.0f ? loudness(v) : m_loudest, below = std::clamp(m_loudest - m_window.range - loud, 0.0f, lower);
            v.push = fromDb(-lower - below);
            v.heard = loud - lower - below > kSilence;
            return !v.heard; });
        m_status.loudest = m_loudest;
        m_status.pushed  = lower;
    }

    void Mixer::block(f32* out)
    {
        const u32 channels = this->channels();
        for (usize b = 0; b < m_buses.size(); ++b)
        {
            Bus& bus = *m_buses[b];
            if (!out && bus.setup.holds) bus.volume = bus.setup.volume;  // nobody moves it there
            bus.held = (bus.setup.holds && bus.volume < 1e-3f) || (b && m_buses[bus.setup.parent]->held);
        }
        // which voices are heard: the loudest
        m_heard.clear();
        for (auto& p : m_voices)
        {
            Voice& v = *p;
            for (usize i = 0; i < v.fades.size();)
            {
                const VoiceFade& f = v.fades[i];
                if (f.at >= m_clock + kMixBlock) { ++i; continue; }
                v.fadeTo   = f.to;
                v.fadeStep = f.seconds > 0.0f ? (std::max)(std::abs(f.to - v.fade), 1e-3f) * kMixBlock / (f.seconds * kMixRate) : 2.0f;
                v.ends     = f.ends;
                if (!v.begun && f.seconds <= 0.0f && f.ends) v.over = true;
                v.fades.erase(v.fades.begin() + static_cast<std::ptrdiff_t>(i));
            }
            const Bus& bus = *m_buses[(std::min<usize>)(v.s.bus, m_buses.size() - 1)];
            const f32 loud = (std::max)(v.s.now.volume, v.s.now.reverb) * (std::max)(v.fade, v.fadeTo) * bus.whole;
            v.heard = loud > 1e-4f && (v.s.at < m_clock + kMixBlock);
            if (v.heard) m_heard.push_back(&v);
            v.level = loud * v.s.priority;
        }
        windowed();
        if (m_heard.size() > mostHeard)
        {
            std::ranges::nth_element(m_heard, m_heard.begin() + mostHeard, std::ranges::greater{}, &Voice::level);
            for (usize i = mostHeard; i < m_heard.size(); ++i) m_heard[i]->heard = false;
            m_heard.resize(mostHeard);
        }

        if (out) { for (auto& b : m_buses) for (u32 c = 0; c < channels; ++c) b->sound[c].fill(0.0f); m_reverb->in.fill(0.0f); }

        alignas(32) f32 left[kMixBlock], right[kMixBlock];
        for (auto& p : m_voices)
        {
            Voice& v = *p;
            if (v.over) continue;
            if (m_buses[(std::min<usize>)(v.s.bus, m_buses.size() - 1)]->held) { std::memset(v.last, 0, sizeof(v.last)); v.lastSend = 0.0f; continue; }
            // One that is not heard any more gets a last block to fade.
            const bool rests = !out || (!v.heard && v.last[0][0] == 0.0f && v.last[0][1] == 0.0f && v.lastSend == 0.0f && std::ranges::all_of(v.last[0], [](f32 g) { return g == 0.0f; }) && std::ranges::all_of(v.last[1], [](f32 g) { return g == 0.0f; }));
            const bool first = !v.begun;
            const bool alive = advance(v, left, right, rests);
            if (v.begun)
            {
                v.fade = approach(v.fade, v.fadeTo, v.fadeStep);
                if (v.ends && v.fade <= 0.0f && v.fadeTo <= 0.0f) v.over = true;
            }
            if (!alive) v.over = true;
            if (rests) { v.now = v.s.now; continue; }

            const VoiceStart& s = v.s;
            const u32 n = (std::min)(s.channels, 2u);
            v.now.cutoff = first ? s.now.cutoff : towards(v.now.cutoff, s.now.cutoff);
            if (!isOpen(v.now.cutoff) || v.filter[0].x != 0.0f)
            {
                const LowPass f(v.now.cutoff);
                for (u32 c = 0; c < n; ++c) { f32* x = c ? right : left; for (u32 i = 0; i < kMixBlock; ++i) x[i] = f(x[i], v.filter[c]); }
                if (isOpen(v.now.cutoff)) v.filter[0] = v.filter[1] = {};
            }
            if (m_window.on)
            {
                f32 sum = 0.0f;
                for (u32 c = 0; c < n; ++c) { const f32* x = c ? right : left; for (u32 i = 0; i < kMixBlock; ++i) sum += x[i] * x[i]; }
                v.body = (std::max)(std::sqrt(sum / static_cast<f32>(kMixBlock * n)), v.body * 0.97f);  // half within 0.12 s
            }
            const f32 volume = v.heard ? s.now.volume * v.fade * v.push : 0.0f, send = v.heard ? s.now.reverb * v.fade * v.push * m_buses[(std::min<usize>)(s.bus, m_buses.size() - 1)]->whole : 0.0f;
            Bus& bus = *m_buses[(std::min<usize>)(s.bus, m_buses.size() - 1)];
            f32 g[2][kMixChannels];
            const bool ears = m_headphones && n == 1 && channels == 2 && s.now.width < 0.99f;
            if (ears)
            {
                const f32 x = std::clamp(s.now.from.x, -1.0f, 1.0f) * (1.0f - s.now.width), behind = std::clamp(-s.now.from.z, 0.0f, 1.0f);
                g[0][0] = volume * 0.7071f * (1.0f - 0.35f * x);
                g[0][1] = volume * 0.7071f * (1.0f + 0.35f * x);
                const f32 side0 = v.side, side1 = first ? x : v.side + (x - v.side) * 0.3f;
                v.side = side1;
                // 0.66 ms from ear to ear; the head takes the high tones from the far one, the outer ear some of those from behind
                const f32 cut[2] = { 20000.0f * std::exp(-2.0f * (std::max)(side1, 0.0f) - 0.7f * behind), 20000.0f * std::exp(-2.0f * (std::max)(-side1, 0.0f) - 0.7f * behind) };
                for (u32 ear = 0; ear < 2; ++ear)
                {
                    const f32 keep = std::exp(-2.0f * kPi32 * cut[ear] / kMixRate), sign = ear ? -1.0f : 1.0f;
                    const f32 g0 = first ? g[0][ear] * (s.fadeIn > 0 ? 0.0f : 1.0f) : v.last[0][ear], dg = (g[0][ear] - g0) / kMixBlock;
                    const f32 d0 = (std::max)(side0 * sign, 0.0f) * 31.0f, dd = ((std::max)(side1 * sign, 0.0f) * 31.0f - d0) / kMixBlock;
                    f32* to = bus.sound[ear].data();
                    for (u32 i = 0; i < kMixBlock; ++i)
                    {
                        const f32 back = d0 + dd * static_cast<f32>(i);
                        const i32 whole = static_cast<i32>(back), k = static_cast<i32>(i) - whole;
                        const f32 t = back - static_cast<f32>(whole);
                        const auto old = [&](i32 j) { return j >= 0 ? left[j] : v.past[static_cast<usize>(64 + j)]; };
                        const f32 x0 = old(k) * (1.0f - t) + old(k - 1) * t;
                        v.shadow[ear] = x0 + (v.shadow[ear] - x0) * keep;
                        to[i] += v.shadow[ear] * (g0 + dg * static_cast<f32>(i));
                    }
                }
                std::memcpy(v.past.data(), left + kMixBlock - 64, 64 * sizeof(f32));
                for (u32 c = 2; c < kMixChannels; ++c) g[0][c] = 0.0f;
                for (f32& x2 : g[1]) x2 = 0.0f;
            }
            else
            {
                gains(s.now, n, g);
                for (u32 c = 0; c < 2; ++c) for (u32 o = 0; o < kMixChannels; ++o) g[c][o] = c < n && o < channels ? g[c][o] * volume : 0.0f;
                for (u32 c = 0; c < n; ++c)
                {
                    const f32* x = c ? right : left;
                    for (u32 o = 0; o < channels; ++o)
                    {
                        const f32 g0 = first && s.fadeIn <= 0.0f ? g[c][o] : v.last[c][o], dg = (g[c][o] - g0) / kMixBlock;
                        if (g0 == 0.0f && dg == 0.0f) continue;
                        f32* to = bus.sound[o].data();
                        for (u32 i = 0; i < kMixBlock; ++i) to[i] += x[i] * (g0 + dg * static_cast<f32>(i));
                    }
                }
            }
            std::memcpy(v.last, g, sizeof(g));
            if (send > 0.0f || v.lastSend > 0.0f)
            {
                const f32 g0 = first && s.fadeIn <= 0.0f ? send : v.lastSend, dg = (send - g0) / kMixBlock;
                f32* to = m_reverb->in.data();
                if (n == 2) for (u32 i = 0; i < kMixBlock; ++i) to[i] += (left[i] + right[i]) * 0.5f * (g0 + dg * static_cast<f32>(i));
                else for (u32 i = 0; i < kMixBlock; ++i) to[i] += left[i] * (g0 + dg * static_cast<f32>(i));
            }
            v.lastSend = send;
            const f32 cutoff = v.now.cutoff;
            v.now = s.now;
            v.now.cutoff = cutoff;
        }
        std::erase_if(m_voices, [&](const std::unique_ptr<Voice>& v) {
            if (!v->over) return false;
            if (v->s.stream) v->s.stream->closed = true;
            m_status.ended.push_back(v->s.id);
            m_byId.erase(v->s.id);
            return true; });

        if (out)
        {
            f32 l[kMixBlock], r[kMixBlock];
            if (m_reverb->want.volume > 0.0f || m_reverb->now.volume > 1e-4f)
            {
                m_reverb->run(l, r);
                Bus& master = *m_buses[0];
                for (u32 i = 0; i < m_ring.size(); ++i)
                {
                    const auto [angle, s] = m_ring[i];
                    const f32* x = angle < 0.0f ? l : r;
                    for (u32 k = 0; k < kMixBlock; ++k) master.sound[s][k] += x[k];
                }
            }
            // what lowers what: measured before anything is lowered
            std::array<f32, kMixBuses> loud{}, want;
            want.fill(1.0f);
            for (usize b = 0; b < m_buses.size(); ++b)
            {
                f32 sum = 0.0f;
                for (u32 c = 0; c < channels; ++c) for (const f32 x : m_buses[b]->sound[c]) sum += x * x;
                loud[b] = std::sqrt(sum / kMixBlock);
            }
            for (usize b = m_buses.size(); b-- > 1;) loud[m_buses[b]->setup.parent] = std::sqrt(loud[m_buses[b]->setup.parent] * loud[m_buses[b]->setup.parent] + loud[b] * loud[b]);
            std::array<f32, kMixBuses> attack{}, release{};
            for (const DuckSetup& d : m_ducks)
            {
                if (d.bus >= m_buses.size() || d.by >= m_buses.size()) continue;
                attack[d.bus]  = (std::max)(d.attack, 0.005f);
                release[d.bus] = (std::max)(d.release, 0.005f);
                if (loud[d.by] > d.threshold) want[d.bus] = (std::min)(want[d.bus], d.lower);
            }
            constexpr f32 kSeconds = static_cast<f32>(kMixBlock) / kMixRate;
            for (usize b = m_buses.size(); b-- > 0;)
            {
                Bus& bus = *m_buses[b];
                const f32 duck = want[b] < bus.duck ? bus.duck + (want[b] - bus.duck) * (1.0f - std::exp(-3.0f * kSeconds / (std::max)(attack[b], 0.005f)))
                                                    : bus.duck + (want[b] - bus.duck) * (1.0f - std::exp(-3.0f * kSeconds / (std::max)(release[b], 0.005f)));
                const f32 volume = bus.volume + (bus.setup.volume - bus.volume) * 0.25f;
                const f32 g0 = bus.volume * bus.duck, dg = (volume * duck - g0) / kMixBlock;
                bus.volume = volume;
                bus.duck   = duck;
                bus.cutoff = towards(bus.cutoff, (std::max)(bus.setup.cutoff, 20.0f));
                const bool filters = !isOpen(bus.cutoff) || bus.filter[0].x != 0.0f;
                const LowPass f(bus.cutoff);
                f32 peak = 0.0f;
                for (u32 c = 0; c < channels; ++c)
                {
                    f32* x = bus.sound[c].data();
                    if (filters) for (u32 i = 0; i < kMixBlock; ++i) x[i] = f(x[i], bus.filter[c]);
                    f32* to = b ? m_buses[bus.setup.parent]->sound[c].data() : x;
                    for (u32 i = 0; i < kMixBlock; ++i)
                    {
                        const f32 y = x[i] * (g0 + dg * static_cast<f32>(i));
                        peak = (std::max)(peak, std::abs(y));
                        if (b) to[i] += y; else to[i] = y;
                    }
                }
                if (filters && isOpen(bus.cutoff)) bus.filter.fill({});
                m_status.peak[b] = (std::max)(m_status.peak[b], peak);
                m_status.duck[b] = duck;
            }
            for (usize b = 0; b < m_buses.size(); ++b) m_buses[b]->whole = m_buses[b]->volume * m_buses[b]->duck * (b ? m_buses[m_buses[b]->setup.parent]->whole : 1.0f);

            // The limiter: one block is held back, so that it is lower before the peak comes.
            constexpr f32 kMost = 0.97f;
            const Bus& master = *m_buses[0];
            f32 peak = 0.0f;
            for (u32 c = 0; c < channels; ++c) for (const f32 x : master.sound[c]) peak = (std::max)(peak, std::abs(x));
            const f32 most = (std::min)({ 1.0f, m_waitingPeak > kMost ? kMost / m_waitingPeak : 1.0f, peak > kMost ? kMost / peak : 1.0f });
            const f32 limit = (std::min)(most, m_limit + kSeconds / 0.25f), dl = (limit - m_limit) / kMixBlock;
            for (u32 i = 0; i < kMixBlock; ++i) for (u32 c = 0; c < channels; ++c) out[i * channels + c] = m_waiting[c][i] * (m_limit + dl * static_cast<f32>(i));
            for (u32 c = 0; c < channels; ++c) m_waiting[c] = master.sound[c];
            m_limit = limit;
            m_waitingPeak = peak;
            m_status.limiter = (std::min)(m_status.limiter, limit);
        }
        m_clock += kMixBlock;
    }

    void Mixer::mix(f32* out, u32 frames)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const u32 channels = this->channels();
        for (u32 i = 0; i < frames; i += kMixBlock)
        {
            if (m_paused) { if (out) std::fill_n(out + static_cast<usize>(i) * channels, static_cast<usize>(kMixBlock) * channels, 0.0f); continue; }
            block(out ? out + static_cast<usize>(i) * channels : nullptr);
        }
        const f64 load = std::chrono::duration<f64>(std::chrono::steady_clock::now() - t0).count() * kMixRate / (std::max)(frames, 1u);
        m_status.load += (load - m_status.load) * 0.05;
    }

    void Mixer::look(MixStatus& to)
    {
        m_status.clock  = m_clock;
        m_status.voices = static_cast<u32>(m_voices.size());
        m_status.heard  = static_cast<u32>(m_heard.size());
        to.ended.insert(to.ended.end(), m_status.ended.begin(), m_status.ended.end());
        for (u32 i = 0; i < kMixBuses; ++i) to.peak[i] = (std::max)(to.peak[i], m_status.peak[i]);
        to.duck = m_status.duck; to.clock = m_status.clock; to.voices = m_status.voices; to.heard = m_status.heard; to.load = m_status.load;
        to.limiter = (std::min)(to.limiter, m_status.limiter);
        to.loudest = m_status.loudest; to.pushed = m_status.pushed;
        to.late += m_status.late;
        m_status.ended.clear();
        m_status.peak.fill(0.0f);
        m_status.limiter = 1.0f;
        m_status.late = 0;
    }

    // ---- self-test ------------------------------------------------------------------------------------------------------
    std::string checkMixer(std::string& report)
    {
        const auto tone = [](f32 hz, f32 seconds, f32 volume, u32 rate = kMixRate) {
            auto s = std::make_shared<std::vector<i16>>(static_cast<usize>(seconds * static_cast<f32>(rate)));
            for (usize i = 0; i < s->size(); ++i) (*s)[i] = static_cast<i16>(std::sin(2.0 * std::numbers::pi * hz * static_cast<f64>(i) / rate) * volume * 32767.0);
            return std::shared_ptr<const std::vector<i16>>(s); };
        const auto voice = [](u64 id, const std::shared_ptr<const std::vector<i16>>& s, bool loop = true) { VoiceStart v; v.id = id; v.samples = s; v.frames = s->size(); v.loop = loop; v.now.width = 0.0f; return v; };
        const auto run = [](Mixer& m, f32 seconds) { const u32 frames = static_cast<u32>(seconds * kMixRate / kMixBlock + 0.5f) * kMixBlock; std::vector<f32> out(static_cast<usize>(frames) * m.channels()); m.mix(out.data(), frames); return out; };
        const auto rms = [](const std::vector<f32>& x, u32 channels, u32 c, f32 from = 0.0f, f32 to = 1.0f) {
            const usize n = x.size() / channels, a = static_cast<usize>(static_cast<f32>(n) * from), b = static_cast<usize>(static_cast<f32>(n) * to);
            f64 sum = 0;
            for (usize i = a; i < b; ++i) sum += static_cast<f64>(x[i * channels + c]) * x[i * channels + c];
            return static_cast<f32>(std::sqrt(sum / static_cast<f64>((std::max<usize>)(b - a, 1)))); };
        const auto crossings = [](const std::vector<f32>& x) { u32 n = 0; for (usize i = 2; i < x.size(); i += 2) n += x[i - 2] < 0.0f && x[i] >= 0.0f; return n; };
        const auto near2 = [](f32 a, f32 b, f32 by) { return std::abs(a - b) <= by; };
        const auto t440 = tone(440.0f, 1.0f, 0.5f);

        {   // level, side, pitch, rate
            Mixer m;
            MixCommands c;
            c.start.push_back(voice(1, t440));
            m.apply(std::move(c));
            std::vector<f32> x = run(m, 1.0f);
            if (!near2(rms(x, 2, 0, 0.1f), 0.25f, 0.005f) || !near2(rms(x, 2, 1, 0.1f), 0.25f, 0.005f)) return std::format("a sound ahead comes out with {:.3f} and {:.3f}, not 0.25", rms(x, 2, 0, 0.1f), rms(x, 2, 1, 0.1f));
            if (const u32 n = crossings(x); n < 435 || n > 441) return std::format("440 Hz come out as {} Hz", n);
            VoiceNow now;
            now.width = 0.0f; now.from = { 1, 0, 0 }; now.pitch = 2.0f;
            c = {};
            c.now.emplace_back(1, now);
            m.apply(std::move(c));
            (void)run(m, 0.1f);
            x = run(m, 1.0f);
            if (rms(x, 2, 0) > 0.001f || !near2(rms(x, 2, 1), 0.3535f, 0.005f)) return "a sound at the right is not at the right";
            for (usize i = 0; i + 1 < x.size(); i += 2) std::swap(x[i], x[i + 1]);
            if (const u32 n = crossings(x); n < 876 || n > 884) return std::format("an octave higher is {} Hz", n);
            Mixer half;
            c = {};
            VoiceStart low = voice(1, tone(440.0f, 1.0f, 0.5f, 22050));
            low.rate = 22050;
            c.start.push_back(low);
            half.apply(std::move(c));
            if (const u32 n = crossings(run(half, 1.0f)); n < 435 || n > 441) return std::format("a clip with 22,050 Hz plays 440 Hz as {}", n);
        }
        {   // a start at a sample, an end, fades without clicks
            Mixer m;
            auto flat = std::make_shared<std::vector<i16>>(1000, static_cast<i16>(16384));
            MixCommands c;
            VoiceStart v = voice(1, flat, false);
            v.at = 5000;
            c.start.push_back(v);
            m.apply(std::move(c));
            const std::vector<f32> x = run(m, 0.2f);
            usize first = 0, last = 0;
            for (usize i = 0; i < x.size() / 2; ++i) if (std::abs(x[i * 2]) > 0.1f) { if (!first) first = i; last = i; }
            if (first != 5000 + kMixBlock || last < first + 995 || last > first + 1001) return std::format("a sound for sample 5000 begins at {} and ends at {}", first - kMixBlock, last - kMixBlock);
            MixStatus s;
            m.look(s);
            if (s.ended.size() != 1 || s.ended[0] != 1 || s.voices != 0) return "a voice that is over does not say so";
            c = {};
            VoiceStart w = voice(2, std::make_shared<const std::vector<i16>>(48000, static_cast<i16>(16384)));
            w.fadeIn = 0.1f;
            c.start.push_back(w);
            c.fade.push_back({ 2, m.clock() + 24000, 0.0f, 0.1f, true });
            m.apply(std::move(c));
            const std::vector<f32> y = run(m, 1.0f);
            f32 jump = 0.0f, high = 0.0f;
            for (usize i = 2; i < y.size(); i += 2) { jump = (std::max)(jump, std::abs(y[i] - y[i - 2])); high = (std::max)(high, y[i]); }
            m.look(s);
            if (jump > 0.002f || !near2(high, 0.3535f, 0.01f) || s.ended.size() != 2) return std::format("a fade jumps by {:.4f}, reaches {:.3f}", jump, high);
        }
        {   // filter
            Mixer m;
            MixCommands c;
            VoiceStart v = voice(1, tone(6000.0f, 1.0f, 0.5f)), w = voice(2, tone(200.0f, 1.0f, 0.5f));
            v.now.cutoff = w.now.cutoff = 600.0f;
            c.start.push_back(v);
            m.apply(std::move(c));
            const f32 high = rms(run(m, 0.5f), 2, 0, 0.3f);
            Mixer k;
            c = {};
            c.start.push_back(w);
            k.apply(std::move(c));
            const f32 low = rms(run(k, 0.5f), 2, 0, 0.3f);
            if (high > 0.004f || low < 0.23f) return std::format("a filter at 600 Hz leaves {:.4f} of 6000 Hz and {:.3f} of 200 Hz", high, low);
        }
        {   // buses, ducking, the limiter
            Mixer m;
            MixCommands c;
            c.buses = std::vector<BusSetup>{ {}, { 0, 0.5f }, { 0, 1.0f } };
            c.ducks = std::vector<DuckSetup>{ { 1, 2, 0.02f, 0.25f, 0.05f, 0.2f } };
            VoiceStart music = voice(1, t440), speech = voice(2, tone(1000.0f, 0.5f, 0.3f), false);
            music.bus = 1; speech.bus = 2; speech.at = 48000;
            speech.now.from = { 1, 0, 0 };
            music.now.from = { -1, 0, 0 };
            c.start.push_back(music);
            c.start.push_back(speech);
            m.apply(std::move(c));
            const std::vector<f32> x = run(m, 3.0f);
            const f32 before = rms(x, 2, 0, 0.1f, 0.3f), during = rms(x, 2, 0, 0.42f, 0.48f), after = rms(x, 2, 0, 0.85f, 1.0f);
            if (!near2(before, 0.1768f, 0.004f) || !near2(during, 0.0442f, 0.004f) || !near2(after, before, 0.004f)) return std::format("music under speech: {:.3f}, {:.3f}, {:.3f}", before, during, after);
            Mixer loud;
            c = {};
            for (u64 i = 0; i < 12; ++i) { VoiceStart v = voice(i + 1, tone(200.0f + 37.0f * static_cast<f32>(i), 1.0f, 0.9f)); v.at = i > 5 ? 24000 : 0; c.start.push_back(v); }
            loud.apply(std::move(c));
            f32 peak = 0.0f;
            for (const f32 v : run(loud, 2.0f)) peak = (std::max)(peak, std::abs(v));
            if (peak > 0.9701f || peak < 0.9f) return std::format("the limiter lets {:.3f} through", peak);
        }
        {   // T26.13: a loud sound pushes the quiet ones away, comes out as loud as it may, and then they come back
            Mixer m;
            MixCommands c;
            c.buses  = std::vector<BusSetup>{ {}, { 0, 1.0f, kOpen, false, true }, { 0, 1.0f } };
            c.window = WindowSetup{ true, -9.03f, 30.0f, 20.0f };  // a sine with half the height
            VoiceStart quiet = voice(1, tone(750.0f, 1.0f, 0.5f)), bang = voice(2, tone(1500.0f, 1.0f, 1.0f), false), menu = voice(3, tone(3000.0f, 1.0f, 0.1f));
            quiet.bus = bang.bus = 1; menu.bus = 2;
            quiet.now.volume = 0.1f; bang.now.volume = 4.0f; bang.at = 48000;
            quiet.now.from = { -1, 0, 0 }; bang.now.from = { 1, 0, 0 };
            quiet.now.width = bang.now.width = 0.0f; menu.now.volume = 0.0f;
            c.start.push_back(quiet); c.start.push_back(bang); c.start.push_back(menu);
            m.apply(std::move(c));
            std::vector<f32> x = run(m, 1.0f);
            const f32 before = rms(x, 2, 0, 0.2f);
            x = run(m, 0.9f);
            // the bang has +12 dB and -3 for a sine, 9 dB; so all go down by 18, and the quiet one, 38 dB below it, by 8 more
            const f32 during = rms(x, 2, 0, 0.3f), loud = rms(x, 2, 1, 0.3f);
            MixStatus s;
            m.look(s);
            x = run(m, 2.5f);
            const f32 after = rms(x, 2, 0, 0.9f), gained = toDb(during) - toDb(before);
            if (!near2(gained, -26.1f, 0.4f) || !near2(toDb(loud), -9.0f, 0.3f) || !near2(after, before, 0.001f) || !near2(s.pushed, 18.0f, 0.3f))
                return std::format("the loudness window: the quiet sound changes by {:.1f} dB, the loud one comes out with {:.1f}, all lowered by {:.1f}, afterwards {:.4f} instead of {:.4f}", gained, toDb(loud), s.pushed, after, before);
        }
        {   // reverb: how long it takes to be 60 dB lower
            for (const f32 decay : { 0.6f, 2.5f })
            {
                Mixer m;
                MixCommands c;
                c.reverb = ReverbSetup{ decay, 0.01f, 20000.0f, 0.0f, 1.0f };
                auto noise = std::make_shared<std::vector<i16>>(4800);
                u32 r = 1;
                for (i16& s : *noise) { r = r * 1664525u + 1013904223u; s = static_cast<i16>(static_cast<i32>(r >> 16) - 32768); }
                VoiceStart v = voice(1, noise, false);
                v.now.volume = 0.0f;
                v.now.reverb = 0.5f;
                c.start.push_back(v);
                m.apply(std::move(c));
                const std::vector<f32> x = run(m, 0.2f + decay);
                const auto level = [&](f32 at) { const f32 n = 0.2f + decay; return toDb(rms(x, 2, 0, (at - 0.05f) / n, (at + 0.05f) / n)); };
                const f32 fall = (level(0.2f) - level(0.2f + decay * 0.6f)) / 0.6f;
                if (level(0.2f) < -40.0f || std::abs(fall - 60.0f) > 9.0f) return std::format("a reverb of {:.1f} s starts with {:.0f} dB and falls by {:.0f} dB in that time", decay, level(0.2f), fall);
            }
        }
        {   // six speakers and headphones
            const f32 none = std::numeric_limits<f32>::quiet_NaN();
            Mixer m({ -30.0f, 30.0f, 0.0f, none, -110.0f, 110.0f });
            MixCommands c;
            VoiceStart v = voice(1, t440);
            v.now.from = { -std::sin(110.0f * kPi32 / 180.0f), 0.0f, std::cos(110.0f * kPi32 / 180.0f) };
            c.start.push_back(v);
            m.apply(std::move(c));
            const std::vector<f32> x = run(m, 0.5f);
            if (!near2(rms(x, 6, 4, 0.1f), 0.3535f, 0.006f) || rms(x, 6, 0) > 0.01f || rms(x, 6, 3) > 0.0f || rms(x, 6, 5) > 0.01f) return "six speakers: a sound from behind left is not there";
            Mixer h;
            c = {};
            c.headphones = true;
            auto click = std::make_shared<std::vector<i16>>(4800);
            for (usize i = 2400; i < 2420; ++i) (*click)[i] = 20000;
            VoiceStart k = voice(1, click, false);
            k.now.from = { 1, 0, 0 };
            c.start.push_back(k);
            h.apply(std::move(c));
            const std::vector<f32> y = run(h, 0.2f);
            usize at[2]{};
            f32 high[2]{};
            for (usize i = 0; i < y.size() / 2; ++i) for (u32 e = 0; e < 2; ++e) if (std::abs(y[i * 2 + e]) > high[e]) { high[e] = std::abs(y[i * 2 + e]); at[e] = i; }
            if (at[0] < at[1] + 20 || at[0] > at[1] + 45 || high[0] > high[1] * 0.7f) return std::format("headphones: the far ear hears a click {} samples later with {:.2f} of its height", static_cast<i64>(at[0]) - static_cast<i64>(at[1]), high[0] / high[1]);
        }
        {   // too many: the quiet ones wait and go on where they would be; what it costs
            Mixer m;
            MixCommands c;
            c.reverb = ReverbSetup{ 2.0f, 0.02f, 6000.0f, 0.5f, 0.5f };
            for (u64 i = 0; i < 400; ++i)
            {
                VoiceStart v = voice(i + 1, t440);
                v.now.volume = 0.001f + 0.00002f * static_cast<f32>(i);
                v.now.cutoff = 5000.0f;
                v.now.reverb = v.now.volume;
                v.now.from = Vec3{ std::sin(static_cast<f32>(i)), 0, std::cos(static_cast<f32>(i)) };
                c.start.push_back(v);
            }
            m.apply(std::move(c));
            const auto t0 = std::chrono::steady_clock::now();
            (void)run(m, 2.0f);
            const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
            MixStatus s;
            m.look(s);
            if (s.voices != 400 || s.heard != 64) return std::format("of 400 voices {} are heard, not 64", s.heard);
            report = std::format("64 of 400 voices with filter and reverb: {:.1f} ms for a second of sound", ms * 0.5);
        }
        return {};
    }
}
