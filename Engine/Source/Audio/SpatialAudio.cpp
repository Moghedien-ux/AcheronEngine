#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Anim/Face.h>
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/Terrain.h>
#include <xaudio2.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <format>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <thread>

namespace acheron::audio
{
    using namespace content;
    using namespace world;
    using ecs::EntityId;

    namespace
    {
        constexpr f32 kSoundSpeed = 343.0f;

        // Reads streams on its own thread: the mixer must never wait for a disk.
        class Loader : NonCopyable
        {
        public:
            ~Loader()
            {
                { std::scoped_lock lock(m_mutex); m_end = true; }
                m_wake.notify_all();
                if (m_thread.joinable()) m_thread.join();
            }
            void add(std::shared_ptr<SoundStream> s)
            {
                { std::scoped_lock lock(m_mutex); m_streams.push_back(std::move(s)); m_new = true; }
                if (!m_thread.joinable()) m_thread = std::thread([this] { run(); });
                m_wake.notify_all();
            }

        private:
            void run()
            {
                std::vector<std::shared_ptr<SoundStream>> now;
                std::unique_lock lock(m_mutex);
                while (!m_end)
                {
                    std::erase_if(m_streams, [](const auto& s) { return s->closed.load(); });
                    now = m_streams;
                    m_new = false;
                    lock.unlock();
                    for (auto& s : now) s->pump();
                    const bool idle = now.empty();
                    now.clear();
                    lock.lock();
                    const auto woken = [&] { return m_end || m_new; };
                    if (idle) m_wake.wait(lock, woken);
                    else (void)m_wake.wait_for(lock, std::chrono::milliseconds(60), woken);
                }
            }
            std::mutex m_mutex;
            std::condition_variable m_wake;
            std::vector<std::shared_ptr<SoundStream>> m_streams;
            std::thread m_thread;
            bool m_end{ false }, m_new{ false };
        };

        // The sound card: one voice of XAudio2 that gets what the mixer makes, ten milliseconds at a time.
        class Output final : public IXAudio2VoiceCallback, public IXAudio2EngineCallback, NonCopyable
        {
        public:
            using Fill = std::function<void(f32*, u32)>;
            ~Output() { close(); }

            // Windows can take a quarter of a second to open a sound card, so that is done beside the game: call this each
            // frame until it is neither Opening nor needed. `make` gets the angles of the speakers and gives what fills a buffer.
            enum class State { Closed, Opening, Open };
            State open(const std::function<Fill(const std::vector<f32>&)>& make)
            {
                if (!m_opening.valid())
                {
                    close();
                    lost = false;
                    m_opening = std::async(std::launch::async, [this] {
                        return SUCCEEDED(XAudio2Create(&m_engine, 0, XAUDIO2_DEFAULT_PROCESSOR)) && m_engine && SUCCEEDED(m_engine->CreateMasteringVoice(&m_master)); });
                }
                if (m_opening.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return State::Opening;
                if (!m_opening.get()) { close(); return State::Closed; }
                XAUDIO2_VOICE_DETAILS d{};
                m_master->GetVoiceDetails(&d);
                DWORD mask = 0;
                m_master->GetChannelMask(&mask);
                const u32 channels = std::clamp(static_cast<u32>(d.InputChannels), 1u, kMixChannels);
                m_channels = channels <= 2 || mask == 0 ? 2 : channels;
                std::vector<f32> speakers{ -30.0f, 30.0f };
                if (m_channels > 2)
                {
                    constexpr f32 none = std::numeric_limits<f32>::quiet_NaN();
                    constexpr f32 kAngles[] = { -30, 30, 0, none, -140, 140, -15, 15, 180, -90, 90 };  // in the order of the bits of the mask
                    speakers.clear();
                    for (u32 bit = 0; bit < 11 && speakers.size() < m_channels; ++bit) if (mask & (1u << bit)) speakers.push_back((bit == 4 || bit == 5) && !(mask & (3u << 9)) ? kAngles[bit] * 110.0f / 140.0f : kAngles[bit]);
                    speakers.resize(m_channels, none);
                }
                m_fill = make(speakers);
                WAVEFORMATEX wf{};
                wf.wFormatTag      = WAVE_FORMAT_IEEE_FLOAT;
                wf.nChannels       = static_cast<WORD>(m_channels);
                wf.nSamplesPerSec  = kMixRate;
                wf.wBitsPerSample  = 32;
                wf.nBlockAlign     = static_cast<WORD>(m_channels * 4);
                wf.nAvgBytesPerSec = kMixRate * wf.nBlockAlign;
                if (FAILED(m_engine->CreateSourceVoice(&m_voice, &wf, XAUDIO2_VOICE_NOPITCH, 1.0f, this))) { close(); return State::Closed; }
                m_engine->RegisterForCallbacks(this);
                for (auto& b : m_buffers) b.assign(static_cast<usize>(kFrames) * m_channels, 0.0f);
                m_end  = false;
                m_free = kBuffers;
                m_thread = std::thread([this] { run(); });
                m_voice->Start();
                return State::Open;
            }
            void close()
            {
                if (m_opening.valid()) (void)m_opening.get();
                { std::scoped_lock lock(m_mutex); m_end = true; }
                m_wake.notify_all();
                if (m_thread.joinable()) m_thread.join();
                if (m_voice) { m_voice->Stop(); m_voice->DestroyVoice(); m_voice = nullptr; }
                if (m_master) { m_master->DestroyVoice(); m_master = nullptr; }
                if (m_engine) { m_engine->Release(); m_engine = nullptr; }
                m_fill = nullptr;
            }
            [[nodiscard]] bool isOpen() const noexcept { return m_voice != nullptr; }
            [[nodiscard]] bool isOpening() const noexcept { return m_opening.valid(); }
            [[nodiscard]] u32 channels() const noexcept { return m_channels; }
            std::atomic<bool> lost{ false };

        private:
            static constexpr u32 kFrames = 512, kBuffers = 3;
            void run()
            {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
                for (u32 next = 0;; next = (next + 1) % kBuffers)
                {
                    {
                        std::unique_lock lock(m_mutex);
                        m_wake.wait(lock, [&] { return m_end || m_free > 0; });
                        if (m_end) return;
                        --m_free;
                    }
                    std::vector<f32>& b = m_buffers[next];
                    m_fill(b.data(), kFrames);
                    XAUDIO2_BUFFER x{};
                    x.AudioBytes = static_cast<UINT32>(b.size() * 4);
                    x.pAudioData = reinterpret_cast<const BYTE*>(b.data());
                    if (FAILED(m_voice->SubmitSourceBuffer(&x))) { lost = true; return; }
                }
            }
            void STDMETHODCALLTYPE OnBufferEnd(void*) noexcept override { { std::scoped_lock lock(m_mutex); ++m_free; } m_wake.notify_one(); }
            void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) noexcept override {}
            void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
            void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
            void STDMETHODCALLTYPE OnBufferStart(void*) noexcept override {}
            void STDMETHODCALLTYPE OnLoopEnd(void*) noexcept override {}
            void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) noexcept override { lost = true; }
            void STDMETHODCALLTYPE OnProcessingPassStart() noexcept override {}
            void STDMETHODCALLTYPE OnProcessingPassEnd() noexcept override {}
            void STDMETHODCALLTYPE OnCriticalError(HRESULT) noexcept override { lost = true; }

            IXAudio2* m_engine{ nullptr };
            IXAudio2MasteringVoice* m_master{ nullptr };
            IXAudio2SourceVoice* m_voice{ nullptr };
            u32 m_channels{ 2 }, m_free{ 0 };
            Fill m_fill;
            std::array<std::vector<f32>, kBuffers> m_buffers;
            std::thread m_thread;
            std::future<bool> m_opening;
            std::mutex m_mutex;
            std::condition_variable m_wake;
            bool m_end{ false };
        };

        std::string_view terrainGround(const Scene& scene, const DVec3& p)
        {
            static constexpr std::string_view kNames[4] = { "Grass", "Rock", "Dirt", "Snow" };
            std::string_view found;
            const auto most = [&](const u8* s) { u32 k = 0; for (u32 i = 1; i < 4; ++i) if (s[i] > s[k]) k = i; found = kNames[k]; };
            scene.registry().each<TerrainComponent, TransformComponent>([&](EntityId, const TerrainComponent& tc, const TransformComponent& tr) {
                if (!found.empty() || tc.resolution < 2 || tc.splatRgba.size() < static_cast<usize>(tc.resolution) * tc.resolution * 4) return;
                const f64 u = (p.x - tr.worldPosition.x) / tc.worldSize + 0.5, v = (p.z - tr.worldPosition.z) / tc.worldSize + 0.5;
                if (u < 0 || v < 0 || u > 1 || v > 1) return;
                const u32 x = static_cast<u32>(u * (tc.resolution - 1) + 0.5), z = static_cast<u32>(v * (tc.resolution - 1) + 0.5);
                most(&tc.splatRgba[(static_cast<usize>(z) * tc.resolution + x) * 4]); });
            if (found.empty())
                scene.registry().each<LargeTerrainComponent, TransformComponent>([&](EntityId, const LargeTerrainComponent& tc, const TransformComponent& tr) {
                    if (!found.empty() || !tc.store) return;
                    const DVec3 c = largeTerrainCorner(tc, tr);
                    const f64 x = (p.x - c.x) / (kTerrainSpacing * 2.0), z = (p.z - c.z) / (kTerrainSpacing * 2.0), last = tc.store->tilesPerSide(0) * static_cast<f64>(kTerrainSplatQuads);
                    if (x < 0 || z < 0 || x >= last || z >= last) return;
                    const u32 ix = static_cast<u32>(x), iz = static_cast<u32>(z);
                    const TerrainTilePtr t = tc.store->tile(0, ix / kTerrainSplatQuads, iz / kTerrainSplatQuads);
                    const usize k = static_cast<usize>(iz % kTerrainSplatQuads + 1) * kTerrainSplatSide + ix % kTerrainSplatQuads + 1;
                    if (t && k < t->splat.size()) most(reinterpret_cast<const u8*>(&t->splat[k])); });
            return found;
        }

        f32 loudnessAt(const Sound& s, f32 distance)
        {
            if (!s.in3D || distance <= s.nearest) return 1.0f;
            if (distance >= s.farthest) return 0.0f;
            const f32 n = (distance - s.nearest) / (s.farthest - s.nearest);
            return s.nearest / distance * (1.0f - n * n);
        }
        f32 between(f32 a, f32 b, f32 t) { return a + (b - a) * t; }
        f32 mixHz(f32 a, f32 b, f32 t) { return std::exp(between(std::log((std::max)(a, 20.0f)), std::log((std::max)(b, 20.0f)), t)); }
    }

    std::string materialOf(const Scene& scene, EntityId e)
    {
        for (u32 up = 0; up < 8 && scene.isValid(e); ++up, e = scene.parentOf(e))
        {
            const ColliderComponent* c = scene.registry().tryGet<ColliderComponent>(e);
            if (c && !c->material.empty()) return c->material;
            if (scene.registry().has<TerrainComponent>(e) || scene.registry().has<LargeTerrainComponent>(e)) return {};
        }
        return {};
    }

    ReverbSetup reverbOf(const SoundZoneComponent& z)
    {
        switch (z.reverb)
        {
            case ZoneReverb::Dry:       return { 0.2f, 0.0f, 6000.0f, 0.0f, 0.0f };
            case ZoneReverb::SmallRoom: return { 0.35f, 0.004f, 5000.0f, 0.8f, 0.30f };
            case ZoneReverb::Room:      return { 0.8f, 0.010f, 5500.0f, 0.7f, 0.32f };
            case ZoneReverb::Hall:      return { 2.4f, 0.025f, 5000.0f, 0.5f, 0.40f };
            case ZoneReverb::Church:    return { 5.0f, 0.040f, 4000.0f, 0.4f, 0.45f };
            case ZoneReverb::Cave:      return { 3.2f, 0.030f, 2600.0f, 0.9f, 0.50f };
            case ZoneReverb::Forest:    return { 1.1f, 0.060f, 2200.0f, 0.3f, 0.14f };
            case ZoneReverb::Pipe:      return { 1.6f, 0.002f, 3000.0f, 1.0f, 0.60f };
            default:                    return { z.decay, z.delay, z.bright, z.early, z.amount };
        }
    }

    struct SpatialAudio::Impl
    {
        struct Part { u64 voice{ 0 }; usize layer{ 0 }; f32 volume{ 0.0f }, pitch{ 0.0f }; };  // dB, half tones
        struct Instance
        {
            u64 id{ 0 }, sound{ 0 };
            std::shared_ptr<const Sound> doc;
            EntityId entity{ ecs::kNullEntity };
            bool follows{ false }, preview{ false }, ending{ false }, placed{ false };
            Vec3 at{}, velocity{};
            f32 volume{ 1.0f }, pitch{ 1.0f }, wall{ 0.0f }, wallTo{ 0.0f }, loud{ 1.0f }, roof{ 0.0f };  // roof: wallTo where no look decides it
            std::vector<std::pair<std::string, std::string>> words;
            std::vector<std::pair<std::string, f32>> numbers;
            std::vector<Part> parts;
        };
        std::vector<Said> said;
        struct Source { u64 instance{ 0 }; u64 made{ 0 }; std::shared_ptr<const Sound> doc; };  // of an Audio Source
        struct MusicVoice { u64 voice{ 0 }; std::string path; f32 volume{ 1.0f }; };
        struct MusicNow
        {
            u64 id{ 0 }, revision{ 0 };
            std::shared_ptr<const Music> doc;
            std::string state, picked;   // picked: the one a fact asked for last
            u64 started{ 0 };            // on the clock of the mixer: where its first beat was
            u64 begins{ 0 }, length{ 0 };
            std::vector<MusicVoice> voices;
            bool ofZone{ false }, preview{ false };
        };
        struct Walker { DVec3 last{}; bool seen{ false }, high[2]{}, air{ false }; f32 way{ 0.0f }, airTime{ 0.0f }, fall{ 0.0f }; };
        struct SnapshotNow { std::string name; f32 weight{ 0.0f }, seconds{ -1.0f }; bool on{ false }, ofZone{ false }; };

        std::mutex mutex;           // of `queue` and `seen`: held only to move them
        MixCommands queue, now;     // `now` is filled by the game's thread
        MixStatus seen;
        std::unique_ptr<Mixer> mixer;
        Loader loader;
        Output output;              // goes first: its thread uses the ones above
        bool recording{ false };
        std::string recordTo;
        std::vector<i16> recorded;
        std::vector<f32> scratch;
        f64 owed{ 0.0 };            // frames, without a sound card
        f32 retry{ 0.0f };
        u64 clock{ 0 };

        const AssetDatabase* assets{ nullptr };
        Scene* stage{ nullptr };  // T26.7: while the game runs
        u64 next{ 1 }, played{ 0 };
        u32 seed{ 0x2545F491 };
        std::vector<Instance> instances;
        std::map<u64, Source> sources;                     // by entity
        std::map<u64, std::shared_ptr<const Sound>> plain; // sounds of single files
        std::map<std::pair<u64, usize>, u32> lastFile;     // by sound and layer
        std::map<u64, f64> lastTime;                       // by sound
        std::map<u64, Walker> walkers;
        std::map<u64, u64> ambience;                       // zone -> instance
        struct Bed { u64 instance{ 0 }, sound{ 0 }; };     // T26.1: rain, wind, the loops of two kinds of weather
        std::array<Bed, 4> beds{};
        std::shared_ptr<const Sound> bedDocs[2], thunderDoc;
        f32 roofed{ 0.0f };                                // how much of the sky is hidden from who listens
        MusicNow music;
        MixDocument mix = standardMix();
        u64 mixSeen{ 0 };
        std::vector<SnapshotNow> snapshots;
        std::map<std::string, f32, std::less<>> player;    // volumes
        std::vector<BusSetup> sent;
        std::optional<bool> windowSent;
        bool headphones{ false };
        ReverbSetup reverbSent;
        Vec3 ear{}, right{ 1, 0, 0 }, up{ 0, 1, 0 }, forward{ 0, 0, 1 }, earVelocity{};
        EntityId earOn{ ecs::kNullEntity };  // who listens
        bool hasEar{ false };
        std::vector<SpatialAudio::Ear> more;  // T25.7: of the other players
        f64 time{ 0.0 };
        std::array<f32, 24> walls{};                       // m to what is around the listener; < 0: nothing
        u32 wallAt{ 0 }, wallsKnown{ 0 };
        usize rayAt{ 0 };
        bool playing{ false };

        ~Impl() { output.close(); }

        f32 random() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return static_cast<f32>(seed >> 8) / 16777216.0f; }

        void newMixer(std::vector<f32> speakers)
        {
            mixer = std::make_unique<Mixer>(std::move(speakers));
            mixer->readsItself = recording;
            now.headphones = headphones;
            sent.clear();
            windowSent.reset();
            reverbSent = { -1.0f };
            mixSeen = 0;
        }

        u32 busOf(const std::string& name) const { const i32 b = mix.bus(name); return b >= 0 ? static_cast<u32>(b) : static_cast<u32>((std::max)(mix.bus("World"), 0)); }

        // A voice for a clip; the caller fills in the rest.
        bool begin(VoiceStart& v, const AudioClipAsset& c, bool loop, u64 offset)
        {
            if (c.frames == 0) return false;
            v.id       = next++;
            v.frames   = c.frames;
            v.channels = c.channels;
            v.rate     = c.sampleRate;
            v.loop     = loop;
            v.offset   = offset % c.frames;
            v.samples  = c.pcm16;
            if (!c.pcm16 && c.stream)
            {
                v.stream = std::make_shared<SoundStream>(c.stream, v.offset, loop, 0, c.frames);
                if (output.isOpen()) loader.add(v.stream);
            }
            return v.samples || v.stream;
        }

        std::shared_ptr<const Sound> plainOf(u64 clip, const std::string& path)
        {
            auto& s = plain[clip];
            if (!s)
            {
                auto made = std::make_shared<Sound>();
                made->most = 24;
                made->nearest = 2.0f;
                made->farthest = 60.0f;
                made->layers.push_back({});
                made->layers[0].cases = { { "", { { path } } } };
                s = std::move(made);
            }
            return s;
        }

        VoiceNow nowOf(const Instance& i, const Part& p, f32 distance, f32 doppler) const
        {
            const Sound& s = *i.doc;
            const SoundLayer& l = s.layers[p.layer];
            VoiceNow n;
            f32 db = p.volume, tones = p.pitch, cutoff = kOpen;
            for (const SoundCurve& c : l.curves)
            {
                f32 x = c.by == "distance" ? distance : 0.0f;
                for (const auto& [name, v] : i.numbers) if (name == c.by) x = v;
                if (c.to == CurveTarget::Volume) db += c.at(x);
                else if (c.to == CurveTarget::Pitch) tones += c.at(x);
                else cutoff = (std::min)(cutoff, c.at(x));
            }
            const f32 by = i.volume * fromDb(s.volume + db), near3D = loudnessAt(s, distance);
            n.volume = std::clamp(by * near3D * (1.0f - 0.55f * i.wall), 0.0f, 16.0f);
            n.pitch  = std::clamp(i.pitch * std::exp2(tones / 12.0f) * doppler, 0.02f, 8.0f);
            if (s.in3D)
            {
                cutoff = (std::min)(cutoff, distance > 20.0f ? kOpen * std::exp(-(distance - 20.0f) / 160.0f) : kOpen);  // air takes the high tones
                if (i.wall > 0.01f) cutoff = mixHz((std::min)(cutoff, kOpen), (std::min)(cutoff, 750.0f), i.wall);
                const Vec3 d = i.at - ear;
                n.from   = distance > 0.01f ? Vec3{ Vec3::dot(d, right), Vec3::dot(d, up), Vec3::dot(d, forward) } / distance : Vec3{ 0, 0, 1 };
                n.width  = (std::max)(s.width, distance < s.nearest ? (1.0f - distance / s.nearest) * 0.7f : 0.0f);
                n.reverb = std::clamp(by * s.reverb * std::sqrt(near3D), 0.0f, 4.0f);
            }
            else
            {
                n.width = kFlat;
                n.reverb = 0.0f;
                if (i.wall > 0.01f) cutoff = mixHz((std::min)(cutoff, kOpen), (std::min)(cutoff, 750.0f), i.wall);  // weather, below a roof
            }
            n.cutoff = std::clamp(cutoff, 20.0f, kOpen);
            return n;
        }

        // T26.1: rain, wind, the loop of a kind and thunder. Below a roof all of it is quieter and duller.
        void updateWeather(world::WeatherNow& w, const AssetDatabase& a, f32 dt)
        {
            const u32 looks = (std::min)(wallsKnown, 10u);  // those that go upwards
            u32 hidden = 0;
            for (u32 k = 0; k < looks; ++k) hidden += walls[k] >= 0.0f;
            const f32 cover = looks > 0 ? static_cast<f32>(hidden) / static_cast<f32>(looks) : 0.0f;
            roofed += (cover - roofed) * std::clamp(dt * 2.5f, 0.0f, 1.0f);
            const auto bedOf = [](const char* path) {
                auto s = std::make_shared<Sound>();
                s->bus = "Ambience"; s->in3D = false; s->most = 2; s->priority = 2.0f; s->fadeIn = 0.4f; s->fadeOut = 1.0f;
                s->layers.push_back({});
                s->layers[0].loops = true;
                s->layers[0].cases = { { "", { { path } } } };
                return s; };
            if (!bedDocs[0])
            {
                bedDocs[0] = bedOf("builtin://audio/rain");
                bedDocs[1] = bedOf("builtin://audio/gale");
                auto t = std::make_shared<Sound>();
                t->bus = "World"; t->most = 4; t->nearest = 100.0f; t->farthest = 400.0f; t->width = 0.55f; t->blocked = false; t->doppler = 0.0f; t->reverb = 0.6f; t->priority = 3.0f; t->fadeOut = 0.6f;
                t->layers.push_back({});
                t->layers[0].cases = { { "", { { "builtin://audio/thunder" } } } };
                // Air takes the crack first: from far away only the rumble is left. "distance" is the way to the strike.
                t->layers[0].curves = { { "distance", CurveTarget::Volume, { { 300.0f, 2.0f }, { 1000.0f, -4.0f }, { 3000.0f, -12.0f }, { 8000.0f, -24.0f }, { 20000.0f, -48.0f } } },
                                        { "distance", CurveTarget::Cutoff, { { 300.0f, 16000.0f }, { 1000.0f, 3800.0f }, { 3000.0f, 950.0f }, { 8000.0f, 260.0f } } } };
                thunderDoc = t;
            }
            static const u64 kRain = AssetDatabase::idFromPath("builtin://audio/rain"), kGale = AssetDatabase::idFromPath("builtin://audio/gale"), kThunder = AssetDatabase::idFromPath("builtin://audio/thunder");
            const f32 blow = std::clamp((w.wind - 5.0f) / 27.0f, 0.0f, 1.0f);
            const f32 volumes[4]{ w.rain > 0.01f ? 0.75f * std::pow(w.rain, 0.6f) : 0.0f, 0.85f * std::pow(blow, 1.4f), w.loops[0].volume, w.loops[1].volume };
            const u64 sounds[4]{ kRain, kGale, w.loops[0].sound, w.loops[1].sound };
            for (usize k = 0; k < beds.size(); ++k)
            {
                Bed& b = beds[k];
                const f32 volume = w.active && sounds[k] != 0 ? volumes[k] * w.volume : 0.0f;
                Instance* i = nullptr;
                for (Instance& x : instances) if (b.instance != 0 && x.id == b.instance && !x.ending) i = &x;
                if (i && (volume <= 0.002f || b.sound != sounds[k])) { end(*i, 1.0f); i = nullptr; b = {}; }
                if (volume <= 0.002f) continue;
                if (!i)
                {
                    SoundCall c;
                    c.sound = sounds[k]; c.at = ear; c.volume = volume;
                    b = { play(a, c, k < 2 ? bedDocs[k] : nullptr), sounds[k] };
                    if (b.instance == 0) continue;
                    i = &instances.back();
                    i->wall = roofed;
                }
                i->volume = volume;
                i->at     = ear;
                i->roof   = roofed;
                if (k == 1) i->pitch = 0.78f + 0.5f * blow;
            }
            for (world::WeatherStrike& s : w.strikes)
            {
                if (s.heard || s.age < s.distance / world::kThunderSpeed) continue;
                s.heard = true;
                if (w.volume <= 0.002f) continue;
                Vec3 to = (s.foot - DVec3(ear)).toFloat() + Vec3{ 0, s.top * 0.4f, 0 };
                to = to.lengthSq() > 1.0f ? to.normalized() : Vec3{ 0, 1, 0 };
                SoundCall c;
                c.sound   = w.thunder != 0 ? w.thunder : kThunder;
                c.at      = ear + to * 30.0f;
                c.volume  = w.volume * (s.bolt ? 1.0f : 0.65f);
                c.pitch   = 0.82f + 0.34f * static_cast<f32>(s.seed >> 24) / 255.0f;
                c.numbers = { { "distance", s.distance } };
                if (play(a, c, w.thunder != 0 ? nullptr : thunderDoc) != 0) { instances.back().roof = roofed; instances.back().wall = roofed; }
            }
        }

        f32 number(const Instance& i, std::string_view name) const { for (const auto& [n, v] : i.numbers) if (n == name) return v; return 0.0f; }

        void end(Instance& i, f32 seconds)
        {
            if (i.ending) return;
            i.ending = true;
            for (const Part& p : i.parts) now.fade.push_back({ p.voice, 0, 0.0f, seconds < 0.0f ? i.doc->fadeOut : seconds, true });
        }

        u64 play(const AssetDatabase& a, const SoundCall& call, std::shared_ptr<const Sound> doc = nullptr)
        {
            assets = &a;
            if (!doc)
            {
                if (const SoundAsset* s = a.sound(call.sound)) doc = s->sound;
                else if (const AudioClipAsset* c = a.audioClip(call.sound)) doc = plainOf(call.sound, c->path);
            }
            if (!doc || doc->layers.empty() || (!mixer && !playing && !call.preview)) return 0;
            if (call.flat && doc->in3D) { auto copy = std::make_shared<Sound>(*doc); copy->in3D = false; copy->bus = "Master"; doc = std::move(copy); }  // T26.9: not one of the sounds the world has
            const f32 distance = (call.at - ear).length();
            if (hasEar && doc->in3D && !doc->loops() && !call.preview && !call.always && distance > doc->farthest) return 0;
            if (doc->pause > 0.0f)
            {
                const auto last = lastTime.find(call.sound);
                if (last != lastTime.end() && time - last->second < doc->pause) return 0;
            }
            // too many of it?
            const f32 loud = call.volume * loudnessAt(*doc, distance);
            i32 count = 0;
            Instance* worst = nullptr;
            for (Instance& i : instances)
            {
                if (i.sound != call.sound || i.ending) continue;
                ++count;
                if (!worst || (doc->whenFull == WhenFull::StopQuietest && i.loud < worst->loud)) worst = &i;
            }
            if (count >= doc->most)
            {
                if (doc->whenFull == WhenFull::PlayNone || (doc->whenFull == WhenFull::StopQuietest && worst->loud >= loud)) return 0;
                end(*worst, 0.03f);
            }
            lastTime[call.sound] = time;

            f32 longest = 0.0f;
            u64 said1 = 0;  // the clip whose words are heard
            Instance i;
            i.id = next++;
            i.sound = call.sound; i.doc = doc; i.entity = call.entity; i.follows = call.entity != ecs::kNullEntity; i.preview = call.preview;
            i.at = call.at; i.volume = call.volume; i.pitch = call.pitch; i.words = call.words; i.numbers = call.numbers; i.loud = loud;
            for (usize k = 0; k < doc->layers.size(); ++k)
            {
                const SoundLayer& l = doc->layers[k];
                if (!l.on || (l.chance < 1.0f && random() >= l.chance)) continue;
                const SoundCase* found = nullptr;
                std::string_view word;
                for (const auto& [n, w] : i.words) if (n == l.by) word = w;
                for (const SoundCase& c : l.cases) if (c.when == word && !l.by.empty()) found = &c;
                if (!found) for (const SoundCase& c : l.cases) if (c.when.empty()) found = &c;
                if (!found || found->files.empty()) continue;
                const u32 files = static_cast<u32>(found->files.size());
                u32& last = lastFile.try_emplace({ call.sound ^ reinterpret_cast<u64>(call.sound ? nullptr : doc.get()), k * 64 + static_cast<usize>(found - l.cases.data()) }, ~0u).first->second;
                u32 pick = 0;
                if (l.order == SoundOrder::InOrder) pick = last + 1 < files ? last + 1 : 0;
                else
                {
                    f32 sum = 0.0f;
                    const auto weight = [&](u32 f) { return l.order == SoundOrder::NoRepeat && files > 1 && f == last ? 0.0f : (std::max)(found->files[f].weight, 0.0f); };
                    for (u32 f = 0; f < files; ++f) sum += weight(f);
                    f32 at = random() * sum;
                    for (u32 f = 0; f < files; ++f) { if (weight(f) <= 0.0f) continue; pick = f; if ((at -= weight(f)) < 0.0f) break; }
                }
                last = pick;
                const SoundFile& file = found->files[pick];
                const AudioClipAsset* clip = a.audioClip(spoken(a, AssetDatabase::idFromPath(file.path)));
                VoiceStart v;
                if (!clip || !begin(v, *clip, l.loops, 0)) continue;
                if (clip->durationSeconds() > longest) { longest = clip->durationSeconds(); said1 = clip->id; }
                Part p{ v.id, k, file.volume + between(l.volumeLow, l.volumeHigh, random()), between(l.pitchLow, l.pitchHigh, random()) };
                v.bus      = busOf(doc->bus);
                v.fadeIn   = doc->fadeIn;
                v.priority = doc->priority;
                if (const f32 delay = between(l.delayLow, l.delayHigh, random()); delay > 0.0f) v.at = clock + static_cast<u64>(delay * kMixRate);
                v.now = nowOf(i, p, distance, 1.0f);
                now.start.push_back(std::move(v));
                i.parts.push_back(p);
            }
            if (i.parts.empty()) return 0;
            if (stage && said1 && stage->isValid(call.entity) && (call.voice || !doc->said.empty() || doc->bus == "Voice"))  // T26.7
                (void)anim::speak(*stage, call.entity, said1, i.id, longest / (std::max)(call.pitch, 0.1f), call.pitch, call.to);
            if (!doc->said.empty() && !call.preview && said.size() < 16) said.push_back({ i.id, doc->speaker, doc->said, longest / (std::max)(call.pitch, 0.1f) });
            instances.push_back(std::move(i));
            ++played;
            return instances.back().id;
        }

        // ---- music ----
        void leave(MusicNow& m, u64 at, f32 seconds) { for (const MusicVoice& v : m.voices) now.fade.push_back({ v.voice, at, 0.0f, seconds, true }); m.voices.clear(); }

        void enter(const AssetDatabase& a, const std::string& name)
        {
            const MusicState* s = music.doc ? music.doc->state(name) : nullptr;
            if (!s) return;
            constexpr u64 kAhead = kMixRate * 3 / 20;  // 0.15 s: until then the first pieces are read
            const bool first = music.voices.empty() || clock < music.begins;
            u64 at = clock + kAhead;
            if (!first)
            {
                const f64 beat = 60.0 / music.doc->beatsPerMinute * kMixRate, unit = s->change == MusicChange::Bar ? beat * music.doc->beatsPerBar : beat;
                if (s->change == MusicChange::Beat || s->change == MusicChange::Bar)
                    at = music.started + static_cast<u64>(std::ceil(static_cast<f64>(at - (std::min)(at, music.started)) / unit - 1e-6) * unit + 0.5);
                if (s->change == MusicChange::End && music.length > 0) at = music.started + (at - (std::min)(at, music.started) + music.length - 1) / music.length * music.length;
            }
            else if (!music.voices.empty()) at = (std::max)(at, music.begins);
            const bool goesOn = s->samePlace && !first;
            const u64 place = goesOn ? at - music.started : 0;
            std::vector<MusicVoice> old = std::move(music.voices);
            music.voices.clear();
            music.length = 0;
            for (const MusicTrack& t : s->tracks)
            {
                const AudioClipAsset* clip = a.audioClip(AssetDatabase::idFromPath(t.path));
                if (!clip) { ACH_LOG_WARN("Audio", "music: there is no file '{}'", t.path); continue; }
                const u64 length = static_cast<u64>(static_cast<f64>(clip->frames) * kMixRate / clip->sampleRate + 0.5);
                music.length = (std::max)(music.length, length);
                const f32 volume = fromDb(music.doc->volume + t.volume);
                if (goesOn && s->loops)
                    if (const auto same = std::ranges::find(old, t.path, &MusicVoice::path); same != old.end())
                    {
                        now.fade.push_back({ same->voice, at, volume / (std::max)(same->volume, 1e-4f), s->fade, false });
                        music.voices.push_back(*same);
                        old.erase(same);
                        continue;
                    }
                VoiceStart v;
                if (!begin(v, *clip, s->loops, static_cast<u64>(static_cast<f64>(place % (std::max<u64>)(length, 1)) * clip->sampleRate / kMixRate + 0.5))) continue;
                v.at       = at;
                v.bus      = busOf(music.doc->bus);
                v.fadeIn   = first ? 0.0f : s->fade;
                v.priority = 100.0f;
                v.now.volume = volume;
                music.voices.push_back({ v.id, t.path, volume });
                now.start.push_back(std::move(v));
            }
            for (const MusicVoice& v : old) now.fade.push_back({ v.voice, at, 0.0f, (std::max)(s->fade, 0.02f), true });
            if (!s->hit.empty() && !first)
                if (const AudioClipAsset* clip = a.audioClip(AssetDatabase::idFromPath(s->hit)))
                {
                    VoiceStart v;
                    if (begin(v, *clip, false, 0)) { v.at = at; v.bus = busOf(music.doc->bus); v.priority = 100.0f; v.now.volume = fromDb(music.doc->volume); now.start.push_back(std::move(v)); }
                }
            if (!goesOn) music.started = at;
            music.begins = at;
            music.state  = name;
        }

        void updateMusic(const AssetDatabase& a, const std::function<bool(const std::string&)>& fact)
        {
            if (!music.id) return;
            const SoundAsset* asset = a.sound(music.id);
            if (!asset || !asset->music) return;
            if (asset->revision != music.revision)  // it was edited
            {
                music.revision = asset->revision;
                music.doc = asset->music;
                leave(music, 0, 0.1f);
                const std::string state = music.doc->state(music.state) ? music.state : music.doc->states.empty() ? std::string() : music.doc->states[0].name;
                enter(a, state);
            }
            if (!music.doc) return;
            if (fact && std::ranges::any_of(music.doc->states, [](const MusicState& s) { return !s.when.empty(); }))
            {
                const MusicState* pick = nullptr;
                for (const MusicState& s : music.doc->states) if (!s.when.empty() && fact(s.when)) { pick = &s; break; }
                if (!pick) for (const MusicState& s : music.doc->states) if (s.when.empty()) { pick = &s; break; }
                if (pick && pick->name != music.picked) { music.picked = pick->name; if (pick->name != music.state) enter(a, pick->name); }
            }
            const MusicState* s = music.doc->state(music.state);
            if (s && !s->loops && !s->then.empty() && music.length > 0 && clock + kMixRate / 4 >= music.started + music.length)
            {
                const u64 at = music.started + music.length;
                const MusicState* t = music.doc->state(s->then);
                if (!t) return;
                // straight after its last sample
                MusicNow was = music;
                music.voices.clear();
                enter(a, t->name);
                const u64 shift = (std::max)(at, clock + kMixRate / 20);
                for (VoiceStart& v : now.start) for (const MusicVoice& m : music.voices) if (v.id == m.voice) v.at = shift;
                music.started = music.begins = shift;
                (void)was;
            }
        }

        // ---- steps ----
        void updateSteps(const Scene& scene, const AssetDatabase& a, f32 dt, SpatialAudioStats& stats)
        {
            const auto& reg = scene.registry();
            reg.each<FootstepsComponent, TransformComponent>([&](EntityId e, const FootstepsComponent& f, const TransformComponent& tr) {
                if (!f.sound.isValid() || dt <= 0.0f) return;
                Walker& w = walkers[e.pack()];
                const DVec3 p = tr.worldPosition;
                Vec3 moved = w.seen ? (p - w.last).toFloat() : Vec3{};
                w.last = p;
                if (!w.seen) { w.seen = true; return; }
                const f32 fallen = -moved.y;
                moved.y = 0.0f;
                const f32 way = moved.length(), speed = way / dt;
                if (way > 3.0f) { w.way = 0.0f; return; }  // it was put somewhere else
                const CharacterControllerComponent* cc = reg.tryGet<CharacterControllerComponent>(e);
                if (!cc) if (const EntityId up2 = scene.parentOf(e); scene.isValid(up2)) cc = reg.tryGet<CharacterControllerComponent>(up2);
                const bool stands = !cc || (cc->grounded && !cc->seated && cc->down <= 0.0f);
                const auto step = [&](const char* move, f32 fast) {
                    std::string ground;
                    if (cc && cc->inWater > 0.04f) ground = "Water";
                    else if (cc && scene.isValid(cc->ground)) ground = materialOf(scene, cc->ground);
                    else
                    {
                        physics::RayHit hit;
                        physics::QueryFilter filter;
                        filter.ignore = e;
                        filter.ignoreParts = true;
                        if (physics::SimPhysics::raycast(scene, p.toFloat() + Vec3{ 0, 0.4f, 0 }, { 0, -1, 0 }, 1.6f, hit, filter)) ground = materialOf(scene, hit.entity);
                    }
                    if (ground.empty()) ground = terrainGround(scene, p);
                    SoundCall c;
                    c.sound = f.sound.id;
                    c.at = p.toFloat();
                    c.volume = f.volume;
                    c.words = { { "ground", std::move(ground) }, { "move", move } };
                    c.numbers = { { "speed", fast } };
                    if (play(a, c)) ++stats.steps;
                    w.way = 0.0f; };
                if (!stands) { w.air = true; w.airTime += dt; w.fall = (std::max)(w.fall, fallen / dt); return; }
                if (w.air)
                {
                    w.air = false;
                    if (w.airTime > 0.2f && cc && !cc->swimming) step("Land", w.fall);
                    w.airTime = w.fall = 0.0f;
                }
                if (speed < 0.25f || (cc && cc->swimming)) { if (speed < 0.05f) w.way = 0.0f; return; }
                w.way += way;
                const f32 stride = f.stride > 0.0f ? f.stride : std::clamp(0.52f + 0.19f * speed, 0.5f, 1.9f);
                // The animation knows when a foot comes down.
                const SkinnedMeshComponent* body = reg.tryGet<SkinnedMeshComponent>(e);
                if (!body) for (const EntityId child : scene.childrenOf(e)) if ((body = reg.tryGet<SkinnedMeshComponent>(child))) break;
                bool down = false, knows = false;
                if (body && f.stride <= 0.0f)
                {
                    static const u32 kFeet[2] = { morphHash("FootContactL"), morphHash("FootContactR") };
                    for (u32 foot = 0; foot < 2; ++foot)
                        for (const auto& [hash, v] : body->curves)
                            if (hash == kFeet[foot]) { const bool high = v > (w.high[foot] ? 0.35f : 0.65f); down = down || (high && !w.high[foot]); w.high[foot] = high; knows = true; }
                }
                if ((down && w.way > stride * 0.35f) || w.way >= stride * (knows ? 1.8f : 1.0f)) step(speed > 3.2f ? "Run" : "Walk", speed);
            });
        }
    };

    SpatialAudio::SpatialAudio() : m_impl(std::make_unique<Impl>()) { m_stats.duck.fill(1.0f); }

    SpatialAudio::~SpatialAudio()
    {
        if (m_impl->recording && !m_impl->recordTo.empty())
        {
            if (writeWav(m_impl->recordTo, m_impl->recorded, 2, kMixRate)) ACH_LOG_INFO("Audio", "{:.1f} s of sound in {}", static_cast<f64>(m_impl->recorded.size()) / (2.0 * kMixRate), m_impl->recordTo);
            else ACH_LOG_WARN("Audio", "Cannot write {}", m_impl->recordTo);
        }
    }

    void SpatialAudio::record(const std::string& wavFile)
    {
        m_impl->output.close();
        m_impl->recording = true;
        m_impl->recordTo  = wavFile;
        m_impl->newMixer({ -30.0f, 30.0f });
    }
    const std::vector<i16>& SpatialAudio::recorded() const noexcept { return m_impl->recorded; }

    std::string SpatialAudio::report() const
    {
        if (m_stats.sounds == 0 && !m_stats.mostVoices) return {};
        return std::format("Sound (T25.6): {} sounds played, up to {} at once, {} steps, {} hits, {} late | CPU {:.3f} ms average over {} frames, {:.3f} ms at most | {}", m_stats.sounds, m_stats.mostVoices, m_stats.steps, m_stats.hits, m_stats.late,
            m_stats.total / (std::max)(m_stats.frames, 1u), m_stats.frames, m_stats.longest, m_impl->recording ? "recorded" : m_impl->output.isOpen() ? std::format("the mixer needs {:.1f} % of a core", m_stats.load * 100.0) : std::string("not heard")) + (m_stats.mostPushed > 0.5f ? std::format(" | loud sounds lowered the others by up to {:.1f} dB", m_stats.mostPushed) : std::string());
    }

    void SpatialAudio::stopAll()
    {
        Impl& d = *m_impl;
        d.now = {};
        d.now.stopAll = true;
        d.stage = nullptr;
        d.now.headphones = d.headphones;
        d.instances.clear();
        d.sources.clear();
        d.walkers.clear();
        d.ambience.clear();
        d.music = {};
        d.snapshots.clear();
        d.lastTime.clear();
        d.sent.clear();
        d.reverbSent = { -1.0f };
        d.mixSeen = 0;
        d.hasEar = false;
        d.playing = false;
        d.wallsKnown = 0;
        m_stats.activeVoices = m_stats.occludedSources = 0;
    }

    void SpatialAudio::beginPlay(Scene& scene, const AssetDatabase& assets)
    {
        stopAll();
        m_impl->assets  = &assets;
        m_impl->playing = true;
        m_impl->stage   = &scene;
        m_stats.steps = m_stats.hits = 0;
        scene.registry().each<AudioSourceComponent>([&](EntityId, AudioSourceComponent& src) {
            src.playing = src.playOnStart && (assets.sound(src.sound.id) || assets.audioClip(src.clip.id));
            src.numbers.clear();
            src.words.clear();
        });
    }

    u64 SpatialAudio::play(const AssetDatabase& assets, const SoundCall& call) { return m_impl->play(assets, call); }

    void SpatialAudio::stop(u64 playing, f32 seconds) { for (Impl::Instance& i : m_impl->instances) if (i.id == playing) { m_impl->end(i, seconds); if (m_impl->stage) anim::stopSpeaking(*m_impl->stage, playing); } }
    bool SpatialAudio::isPlaying(u64 playing) const { for (const Impl::Instance& i : m_impl->instances) if (i.id == playing) return !i.ending; return false; }
    void SpatialAudio::setPlace(u64 playing, const Vec3& at) { for (Impl::Instance& i : m_impl->instances) if (i.id == playing) i.at = at; }
    void SpatialAudio::setNumber(u64 playing, std::string_view name, f32 value)
    {
        for (Impl::Instance& i : m_impl->instances)
        {
            if (i.id != playing) continue;
            for (auto& [n, v] : i.numbers) if (n == name) { v = value; return; }
            i.numbers.emplace_back(name, value);
        }
    }

    void SpatialAudio::playOneShot(const AssetDatabase& assets, u64 clipId, const Vec3& worldPos, f32 volume, f32 pitch)
    {
        SoundCall c;
        c.sound = clipId; c.at = worldPos; c.volume = volume; c.pitch = pitch;
        (void)m_impl->play(assets, c);
    }

    void SpatialAudio::collided(const Scene& scene, const AssetDatabase& assets, std::span<const physics::CollisionEvent> events)
    {
        static const u64 kPlain = AssetDatabase::idFromPath("builtin://audio/impact");
        u32 rest = 12;
        for (const physics::CollisionEvent& ev : events)
        {
            if (ev.impactSpeed <= 2.2f || rest == 0) continue;
            --rest;
            SoundCall c;
            c.sound = m_impl->mix.hits.empty() ? 0 : AssetDatabase::idFromPath(m_impl->mix.hits);
            if (!assets.sound(c.sound)) c.sound = kPlain;
            c.at     = ev.point;
            c.volume = std::clamp((ev.impactSpeed - 2.0f) * 0.12f, 0.1f, 0.9f);
            std::string ground = materialOf(scene, ev.entityA);
            if (ground.empty()) ground = materialOf(scene, ev.entityB);
            c.words   = { { "ground", std::move(ground) } };
            c.numbers = { { "speed", ev.impactSpeed } };
            if (m_impl->play(assets, c)) ++m_stats.hits;
        }
    }

    void SpatialAudio::playMusic(const AssetDatabase& assets, u64 id, std::string state, bool preview)
    {
        Impl& d = *m_impl;
        const SoundAsset* a = assets.sound(id);
        if (!a || !a->music || a->music->states.empty()) { stopMusic(); return; }
        if (d.music.id != id)
        {
            d.leave(d.music, 0, 1.0f);
            d.music = {};
            d.music.id = id;
            d.music.doc = a->music;
            d.music.revision = a->revision;
        }
        d.music.preview = preview;
        d.music.ofZone  = false;
        if (state.empty() && d.music.state.empty())
        {
            const MusicState* pick = nullptr;
            if (fact) for (const MusicState& s : a->music->states) if (!s.when.empty() && fact(s.when)) { pick = &s; break; }
            if (!pick) for (const MusicState& s : a->music->states) if (s.when.empty()) { pick = &s; break; }
            state = pick ? pick->name : a->music->states[0].name;
            d.music.picked = state;
        }
        if (!state.empty() && state != d.music.state) d.enter(assets, state);
    }
    void SpatialAudio::setMusicState(const AssetDatabase& assets, const std::string& state) { if (m_impl->music.id && state != m_impl->music.state) m_impl->enter(assets, state); }
    void SpatialAudio::stopMusic(f32 seconds) { m_impl->leave(m_impl->music, 0, seconds); m_impl->music = {}; }
    const std::string& SpatialAudio::musicState() const noexcept { return m_impl->music.state; }
    u64 SpatialAudio::music() const noexcept { return m_impl->music.id; }
    f64 SpatialAudio::musicSeconds() const noexcept { return m_impl->music.id && m_impl->clock > m_impl->music.started ? static_cast<f64>(m_impl->clock - m_impl->music.started) / kMixRate : 0.0; }

    void SpatialAudio::setSnapshot(const std::string& name, bool on, f32 seconds)
    {
        for (Impl::SnapshotNow& s : m_impl->snapshots) if (s.name == name) { s.on = on; s.seconds = seconds; return; }
        if (on) m_impl->snapshots.push_back({ name, 0.0f, seconds, true });
    }
    void SpatialAudio::setBusVolume(const std::string& bus, f32 volume) { m_impl->player[bus] = std::clamp(volume, 0.0f, 2.0f); }
    f32 SpatialAudio::busVolume(const std::string& bus) const { const auto it = m_impl->player.find(bus); return it == m_impl->player.end() ? 1.0f : it->second; }
    std::vector<SpatialAudio::Said> SpatialAudio::takeSaid() { return std::exchange(m_impl->said, {}); }
    void SpatialAudio::moreEars(std::span<const Ear> ears) { m_impl->more.assign(ears.begin(), ears.end()); }
    void SpatialAudio::setHeadphones(bool on) { if (on != m_impl->headphones) { m_impl->headphones = on; m_impl->now.headphones = on; } }

    void SpatialAudio::update(Scene& scene, const AssetDatabase& assets, f32 dt, const Vec3& fallbackPos, const Vec3& fallbackFwd, const Vec3& fallbackUp, bool isPlaying, bool frozen)
    {
        ACH_PROFILE_SCOPE("Sound");
        const auto t0 = std::chrono::steady_clock::now();
        Impl& d = *m_impl;
        d.assets = &assets;
        if (!isPlaying && d.playing) stopAll();
        const bool previews = std::ranges::any_of(d.instances, &Impl::Instance::preview) || d.music.preview;
        if (!isPlaying && !previews && !d.recording && d.now.empty() && d.instances.empty()) { m_stats.activeVoices = 0; m_stats.peak.fill(0.0f); m_stats.milliseconds = 0.0; return; }
        d.playing = isPlaying;

        // The sound card is opened when something can be heard for the first time, and again when it was pulled out.
        if (d.output.isOpen() && d.output.lost) { d.output.close(); stopAll(); d.mixer.reset(); d.queue = {}; d.now = {}; d.retry = 1.0f; m_stats.hardwareReady = false; ACH_LOG_WARN("Audio", "The sound card is gone; trying again."); }
        d.retry -= dt;
        if (!m_muted && !d.recording && !d.output.isOpen() && d.retry <= 0.0f)
        {
            const Output::State state = d.output.open([&](const std::vector<f32>& speakers) -> Output::Fill {
                d.newMixer(speakers);
                return [&d](f32* out, u32 frames) {
                    {
                        MixCommands c;
                        { std::scoped_lock lock(d.mutex); c = std::move(d.queue); d.queue = {}; }
                        if (!c.empty()) d.mixer->apply(std::move(c));
                    }
                    d.mixer->mix(out, frames);
                    std::scoped_lock lock(d.mutex);
                    d.mixer->look(d.seen); }; });
            m_stats.hardwareReady = state == Output::State::Open;
            if (state == Output::State::Closed) { d.retry = 3.0f; d.queue.append(std::move(d.now)); d.now = std::move(d.queue); d.queue = {}; }  // there is none: the mixer goes on for itself
            if (m_stats.hardwareReady) ACH_LOG_INFO("Audio", "Sound: {} speakers, own mixer at {} Hz.", d.output.channels(), kMixRate);
        }
        if (!d.mixer) d.newMixer({ -30.0f, 30.0f });

        // ---- what the mixer did ----
        MixStatus seen;
        seen.limiter = 1.0f;
        if (d.output.isOpen()) { std::scoped_lock lock(d.mutex); seen = d.seen; d.seen.ended.clear(); d.seen.late = 0; d.seen.peak = {}; }  // the rest stays until the next buffer
        else d.mixer->look(seen);
        d.clock = (std::max)(d.clock, seen.clock);
        if (d.clock > seen.clock + kMixRate * 4) d.clock = seen.clock;  // another mixer
        for (const u64 id : seen.ended)
            for (Impl::Instance& i : d.instances) std::erase_if(i.parts, [&](const Impl::Part& p) { return p.voice == id; });
        std::erase_if(d.instances, [](const Impl::Instance& i) { return i.parts.empty(); });
        m_stats.heard = seen.heard;
        m_stats.late += seen.late;
        m_stats.load  = seen.load;
        m_stats.peak  = seen.peak;
        m_stats.duck  = seen.duck;
        m_stats.loudest = seen.loudest; m_stats.pushed = seen.pushed;
        m_stats.mostPushed = (std::max)(m_stats.mostPushed, seen.pushed);
        d.time += dt;

        // ---- the mixer document ----
        if (d.mixSeen != assets.soundChanges())
        {
            d.mixSeen = assets.soundChanges();
            const SoundAsset* m = assets.sound(AssetDatabase::idFromPath(kProjectMix));
            d.mix = m && m->mix ? *m->mix : standardMix();
            std::vector<DuckSetup> ducks;
            for (const Duck& k : d.mix.ducks)
                if (const i32 bus = d.mix.bus(k.bus), by = d.mix.bus(k.by); bus > 0 && by >= 0 && bus != by) ducks.push_back({ static_cast<u32>(bus), static_cast<u32>(by), fromDb(k.threshold), fromDb(k.lower), k.attack, k.release });
            d.now.ducks = std::move(ducks);
            d.sent.clear();
            d.windowSent.reset();
            // a sound that was edited while it loops begins again
            for (Impl::Instance& i : d.instances)
                if (const SoundAsset* s = assets.sound(i.sound); s && s->sound && s->sound != i.doc)
                {
                    if (s->sound->layers.size() == i.doc->layers.size() && !i.doc->loops()) i.doc = s->sound;
                    else d.end(i, 0.05f);
                }
            for (auto it = d.sources.begin(); it != d.sources.end();) { if (const SoundAsset* s = assets.sound(it->second.made); s && s->sound != it->second.doc) it = d.sources.erase(it); else ++it; }
        }

        // ---- who listens ----
        const Vec3 before = d.ear;
        d.ear = fallbackPos;
        d.earOn = ecs::kNullEntity;
        d.forward = fallbackFwd.normalized();
        d.up = fallbackUp.normalized();
        f32 masterVolume = 1.0f;
        if (isPlaying)
            scene.registry().each<AudioListenerComponent, TransformComponent>([&](EntityId e, const AudioListenerComponent& l, const TransformComponent& tr) {
                if (!l.active) return;
                d.ear     = tr.world.getTranslation();
                d.earOn   = e;
                if (const auto* cc = scene.registry().tryGet<CharacterControllerComponent>(e)) d.ear.y += cc->height * 0.92f;  // its origin is at the feet
                d.forward = tr.world.transformVector({ 0, 0, 1 }).normalized();
                d.up      = tr.world.transformVector({ 0, 1, 0 }).normalized();
                masterVolume = l.masterVolume;
            });
        d.right = Vec3::cross(d.up, d.forward).normalized();
        const Ear first{ d.ear, d.forward, d.up, d.earOn };
        const f32 perSecond = dt > 1e-4f ? 1.0f / dt : 0.0f;
        d.earVelocity = d.hasEar ? (d.ear - before) * perSecond : Vec3{};
        if (d.earVelocity.lengthSq() > 150.0f * 150.0f) d.earVelocity = {};  // a cut
        d.hasEar = true;
        m_stats.masterVolume = m_muted ? 0.0f : masterVolume;

        // ---- zones ----
        ReverbSetup reverb{ 1.2f, 0.02f, 5500.0f, 0.5f, 0.0f };
        const SoundZoneComponent* musicZone = nullptr;
        for (Impl::SnapshotNow& s : d.snapshots) if (s.ofZone) s.on = false;
        if (isPlaying)
        {
            // What is around the listener: one look per frame, 24 directions.
            if (d.mix.surroundings > 0.0f || scene.weatherNow().active)
            {
                for (u32 n = 0; n < (d.wallsKnown < d.walls.size() ? 4u : 1u); ++n)
                {
                    const u32 k = d.wallAt++ % static_cast<u32>(d.walls.size());
                    const f32 y = 1.0f - 2.0f * (static_cast<f32>(k) + 0.5f) / static_cast<f32>(d.walls.size()), r = std::sqrt((std::max)(0.0f, 1.0f - y * y)), a = 2.39996323f * static_cast<f32>(k);
                    physics::RayHit hit;
                    physics::QueryFilter filter;
                    filter.layers = 1;  // walls, not people and things
                    filter.ignore = d.earOn;
                    filter.ignoreParts = true;
                    d.walls[k] = physics::SimPhysics::raycast(scene, d.ear, { r * std::cos(a), y, r * std::sin(a) }, 45.0f, hit, filter) ? hit.distance : -1.0f;
                    d.wallsKnown = (std::min)(d.wallsKnown + 1, static_cast<u32>(d.walls.size()));
                }
                f32 sum = 0.0f;
                u32 hits = 0;
                for (u32 k = 0; k < d.wallsKnown; ++k) if (d.walls[k] >= 0.0f) { sum += d.walls[k]; ++hits; }
                if (hits > 0)
                {
                    const f32 way = sum / static_cast<f32>(hits) * 1.6f, closed = std::clamp((static_cast<f32>(hits) / static_cast<f32>(d.wallsKnown) - 0.5f) / 0.5f, 0.0f, 1.0f);
                    reverb.decay  = std::clamp(0.27f * way * (0.35f + 0.65f * closed), 0.2f, 5.0f);
                    reverb.delay  = std::clamp(way / kSoundSpeed, 0.001f, 0.06f);
                    reverb.volume = d.mix.surroundings * 0.55f * closed * closed;
                }
            }
            struct Inside { const SoundZoneComponent* zone; EntityId e; f32 weight; };
            std::vector<Inside> inside;
            scene.registry().each<SoundZoneComponent, TransformComponent>([&](EntityId e, const SoundZoneComponent& z, const TransformComponent& tr) {
                if (!z.enabled) return;
                f32 depth = 1e9f;
                if (z.shape != ZoneShape::Everywhere)
                {
                    const Vec3 p = tr.world.inverse().transformPoint(d.ear);
                    const Vec3 s{ tr.world.transformVector({ 1, 0, 0 }).length(), tr.world.transformVector({ 0, 1, 0 }).length(), tr.world.transformVector({ 0, 0, 1 }).length() };
                    if (z.shape == ZoneShape::Box) depth = std::abs(p.y) > z.size.y * 0.5f ? 0.0f : (std::min)((z.size.x * 0.5f - std::abs(p.x)) * s.x, (z.size.z * 0.5f - std::abs(p.z)) * s.z);  // who stands on its floor is not at its rim
                    else depth = (z.radius - p.length()) * s.x;
                }
                if (depth > 0.0f) inside.push_back({ &z, e, z.fade > 0.0f ? (std::min)(depth / z.fade, 1.0f) : 1.0f });
            });
            std::ranges::stable_sort(inside, {}, [](const Inside& i) { return i.zone->priority; });
            for (const Inside& i : inside)
            {
                const SoundZoneComponent& z = *i.zone;
                if (z.reverb != ZoneReverb::Keep)
                {
                    const ReverbSetup r = reverbOf(z);
                    const f32 w = i.weight, tail = reverb.volume <= 0.0f ? 1.0f : w;  // from nothing there is no other kind to come from
                    reverb = { between(reverb.decay, r.decay, tail), between(reverb.delay, r.delay, tail), between(reverb.bright, r.bright, tail), between(reverb.early, r.early, tail), between(reverb.volume, r.volume, w) };
                }
                if (z.music.isValid()) musicZone = &z;
                if (!z.snapshot.empty()) { setSnapshot(z.snapshot, true); for (auto& s : d.snapshots) if (s.name == z.snapshot) s.ofZone = true; }
                if (z.ambience.isValid())
                {
                    u64& a = d.ambience[i.e.pack()];
                    if (!this->isPlaying(a))
                    {
                        SoundCall c;
                        c.sound = z.ambience.id;
                        c.at    = d.ear;
                        c.volume = 0.0f;
                        a = d.play(assets, c);
                    }
                    for (Impl::Instance& k : d.instances) if (k.id == a) { k.volume = z.ambienceVolume * i.weight; k.at = d.ear; }
                }
            }
            for (auto it = d.ambience.begin(); it != d.ambience.end();)
            {
                if (std::ranges::none_of(inside, [&](const Inside& i) { return i.e.pack() == it->first && i.zone->ambience.isValid(); })) { stop(it->second, 0.3f); it = d.ambience.erase(it); }
                else ++it;
            }
            if (musicZone)
            {
                if (d.music.id != musicZone->music.id || (!musicZone->musicState.empty() && !d.music.ofZone)) { playMusic(assets, musicZone->music.id, musicZone->musicState); d.music.ofZone = d.music.id != 0; }
            }
            else if (d.music.ofZone) stopMusic(3.0f);
        }

        // ---- things that happen ----
        if (isPlaying && !frozen) d.updateWeather(scene.weatherNow(), assets, dt);
        if (isPlaying && !frozen)
        {
            d.updateSteps(scene, assets, dt, m_stats);
            // Audio Sources
            scene.registry().each<AudioSourceComponent, TransformComponent>([&](EntityId e, AudioSourceComponent& src, const TransformComponent& tr) {
                const u64 key = e.pack(), what = src.sound.isValid() ? src.sound.id : src.clip.id;
                const auto it = d.sources.find(key);
                if (!src.playing || !what)
                {
                    if (it != d.sources.end()) { stop(it->second.instance, src.sound.isValid() ? -1.0f : 0.03f); d.sources.erase(it); }
                    src.currentGain = 0.0f;
                    return;
                }
                Impl::Source& s = d.sources[key];
                if (s.instance && s.made != what) { stop(s.instance); s = {}; }
                Impl::Instance* i = nullptr;
                for (Impl::Instance& k : d.instances) if (k.id == s.instance) i = &k;
                if (s.instance && (!i || i->ending)) { src.playing = false; src.currentGain = 0.0f; d.sources.erase(key); return; }  // it is over
                if (const SoundAsset* a = assets.sound(what)) s.doc = a->sound;
                else if (const AudioClipAsset* c = assets.audioClip(what))
                {
                    const Sound& o = s.doc ? *s.doc : *d.plainOf(what, c->path);
                    if (!s.doc || o.nearest != src.minDistance || o.farthest != (std::max)(src.maxDistance, src.minDistance + 0.5f) || o.in3D != src.spatial3D || o.blocked != src.occlusion || o.doppler != src.dopplerScale)
                    {
                        auto made = std::make_shared<Sound>();
                        made->nearest = (std::max)(src.minDistance, 0.1f); made->farthest = (std::max)(src.maxDistance, src.minDistance + 0.5f); made->in3D = src.spatial3D; made->blocked = src.occlusion; made->doppler = src.dopplerScale;
                        made->most = 256;
                        made->layers.push_back({});
                        made->layers[0].loops = src.loop;
                        made->layers[0].cases = { { "", { { c->path } } } };
                        s.doc = made;
                        if (i) i->doc = made;
                    }
                }
                if (!s.doc) return;
                if (!s.instance)
                {
                    if (!s.doc->loops() && s.doc->in3D && (tr.world.getTranslation() - d.ear).length() > s.doc->farthest) { src.playing = false; return; }
                    SoundCall c;
                    c.sound = what; c.entity = e; c.at = tr.world.getTranslation(); c.volume = src.volume; c.pitch = src.pitch; c.words = src.words; c.numbers = src.numbers;
                    s.instance = d.play(assets, c, s.doc);
                    s.made = what;
                    if (!s.instance) { d.sources.erase(key); if (!s.doc || !s.doc->loops()) src.playing = false; return; }
                    i = &d.instances.back();
                }
                i->volume = src.volume;
                i->pitch  = src.pitch;
                i->numbers = src.numbers;
                src.currentOcclusion = i->wall;
                src.currentGain      = i->loud;
            });
            for (auto it = d.sources.begin(); it != d.sources.end();)
            {
                const EntityId e = EntityId::unpack(it->first);
                if (!scene.isValid(e) || !scene.registry().has<AudioSourceComponent>(e)) { stop(it->second.instance, 0.1f); it = d.sources.erase(it); }
                else ++it;
            }
        }
        d.updateMusic(assets, isPlaying ? fact : std::function<bool(const std::string&)>{});

        // ---- every sound that plays ----
        u32 walls = 0, rays = 8;
        for (usize n = 0; n < d.instances.size(); ++n)
        {
            Impl::Instance& i = d.instances[n];
            if (!d.more.empty())  // T25.7
            {
                const Vec3 from = i.follows && scene.isValid(i.entity) ? scene.transform(i.entity).world.getTranslation() : i.at;
                const Ear* to = &first;
                for (const Ear& o : d.more) if ((o.at - from).lengthSq() < (to->at - from).lengthSq()) to = &o;
                d.ear = to->at; d.forward = to->forward; d.up = to->up; d.earOn = to->on;
                d.right = Vec3::cross(d.up, d.forward).normalized();
            }
            const bool there = i.follows && scene.isValid(i.entity);
            if (i.follows && !there) { i.follows = false; if (i.doc->loops()) d.end(i, 0.2f); }
            if (there)
            {
                const Vec3 p = scene.transform(i.entity).world.getTranslation();
                Vec3 v = i.placed ? (p - i.at) * perSecond : Vec3{};
                if (v.lengthSq() > 150.0f * 150.0f) v = {};
                i.velocity = i.velocity + (v - i.velocity) * (i.placed ? 0.4f : 0.0f);
                i.at = p;
            }
            const f32 distance = i.doc->in3D ? (i.at - d.ear).length() : 0.0f;
            i.loud = i.volume * loudnessAt(*i.doc, distance);
            if (i.doc->in3D && i.doc->blocked && isPlaying && distance > 0.3f && distance < i.doc->farthest)
            {
                // A few looks per frame, in turn; one that has just begun at once.
                if (!i.placed || (rays > 0 && (n + d.rayAt) % (std::max<usize>)(d.instances.size() / 8, 1) == 0))
                {
                    if (rays > 0) --rays;
                    physics::RayHit hit;
                    bool wall = physics::SimPhysics::raycast(scene, i.at + (d.ear - i.at) * (0.2f / distance), (d.ear - i.at) / distance, distance - 0.25f, hit, i.entity);
                    for (EntityId e = hit.entity; wall && scene.isValid(e); e = scene.parentOf(e)) wall = e != d.earOn;  // the body of who listens is none
                    i.wallTo = wall ? 1.0f : 0.0f;
                    if (!i.placed) i.wall = i.wallTo;
                }
            }
            else i.wallTo = i.roof;
            i.placed = true;
            i.wall += (i.wallTo - i.wall) * std::clamp(dt * 8.0f, 0.0f, 1.0f);
            if (i.wall > 0.25f) ++walls;
            f32 doppler = 1.0f;
            if (i.doc->in3D && i.doc->doppler > 0.0f && distance > 0.1f)
            {
                const Vec3 to = (i.at - d.ear) / distance;
                const f32 mine = std::clamp(Vec3::dot(d.earVelocity, to) * i.doc->doppler, -170.0f, 170.0f), its = std::clamp(Vec3::dot(i.velocity, to) * i.doc->doppler, -170.0f, 170.0f);
                doppler = (kSoundSpeed + mine) / (kSoundSpeed + its);
            }
            for (const Impl::Part& p : i.parts) d.now.now.emplace_back(p.voice, d.nowOf(i, p, distance, doppler));
        }
        ++d.rayAt;
        d.ear = first.at; d.forward = first.forward; d.up = first.up; d.earOn = first.on;
        d.right = Vec3::cross(d.up, d.forward).normalized();

        // ---- buses: the document, snapshots, what the player wants ----
        setSnapshot("Paused", frozen);
        std::vector<BusSetup> buses(d.mix.buses.size());
        for (usize b = 0; b < buses.size(); ++b)
        {
            const Bus& bus = d.mix.buses[b];
            const auto own = d.player.find(bus.name);
            buses[b] = { static_cast<u32>((std::max)(d.mix.bus(bus.into), 0)), fromDb(bus.volume) * (own == d.player.end() ? 1.0f : own->second), std::clamp(bus.cutoff, 20.0f, kOpen), false, bus.window };
        }
        if (const bool on = d.mix.window && window; d.windowSent != on) { d.windowSent = on; d.now.window = WindowSetup{ on, d.mix.loudest, (std::max)(d.mix.range, 0.0f), (std::max)(d.mix.recover, 0.1f) }; }
        for (Impl::SnapshotNow& s : d.snapshots)
        {
            const auto doc = std::ranges::find(d.mix.snapshots, s.name, &Snapshot::name);
            const f32 seconds = s.seconds >= 0.0f ? s.seconds : doc != d.mix.snapshots.end() ? doc->fade : 0.0f;
            const f32 step = seconds > 0.0f ? (std::max)(dt, frozen ? 1.0f / 60.0f : 0.0f) / seconds : 1.0f;
            s.weight = std::clamp(s.weight + (s.on ? step : -step), 0.0f, 1.0f);
            if (doc == d.mix.snapshots.end()) continue;
            // Behind the menu, what can not be heard stands still. Music does not: its beats are on the clock of the mixer.
            if (frozen && s.name == "Paused")
                for (const SnapshotBus& k : doc->buses)
                    if (const i32 b = d.mix.bus(k.bus); b > 0 && k.volume <= -80.0f)
                    {
                        bool music = false;
                        for (i32 m = d.mix.bus(d.music.doc ? d.music.doc->bus : "Music"); m > 0; m = d.mix.bus(d.mix.buses[static_cast<usize>(m)].into)) music = music || m == b;
                        buses[static_cast<usize>(b)].holds = !music;
                    }
            for (const SnapshotBus& k : doc->buses)
                if (const i32 b = d.mix.bus(k.bus); b >= 0) { buses[static_cast<usize>(b)].volume *= between(1.0f, fromDb(k.volume), s.weight); buses[static_cast<usize>(b)].cutoff = (std::min)(buses[static_cast<usize>(b)].cutoff, mixHz(kOpen, k.cutoff, s.weight)); }
        }
        std::erase_if(d.snapshots, [](const Impl::SnapshotNow& s) { return !s.on && s.weight <= 0.0f; });
        if (!buses.empty()) buses[0].volume *= m_muted || m_silent ? 0.0f : std::clamp(masterVolume, 0.0f, 2.0f);
        if (!std::ranges::equal(buses, d.sent, [](const BusSetup& a, const BusSetup& b) { return a.parent == b.parent && a.volume == b.volume && a.cutoff == b.cutoff && a.holds == b.holds && a.window == b.window; })) { d.sent = buses; d.now.buses = std::move(buses); }
        if (std::memcmp(&reverb, &d.reverbSent, sizeof(reverb)) != 0) { d.reverbSent = reverb; d.now.reverb = reverb; }
        m_stats.reverb = reverb;

        // ---- to the mixer ----
        if (d.output.isOpen() || d.output.isOpening()) { std::scoped_lock lock(d.mutex); d.queue.append(std::move(d.now)); }  // what begins while the card opens waits for it
        else
        {
            d.mixer->apply(std::move(d.now));
            d.owed += static_cast<f64>(dt) * kMixRate;
            const u32 frames = static_cast<u32>((std::min)(d.owed, static_cast<f64>(kMixRate)) / kMixBlock) * kMixBlock;
            d.owed = (std::min)(d.owed - frames, static_cast<f64>(kMixBlock));
            if (frames > 0)
            {
                d.scratch.resize(static_cast<usize>(frames) * d.mixer->channels());
                d.mixer->mix(d.recording ? d.scratch.data() : nullptr, frames);
                if (d.recording) for (const f32 x : d.scratch) d.recorded.push_back(static_cast<i16>(std::lround(std::clamp(x, -1.0f, 1.0f) * 32767.0f)));
            }
        }
        d.now = {};
        m_stats.activeVoices    = static_cast<u32>(d.instances.size() + d.music.voices.size());
        m_stats.occludedSources = walls;
        m_stats.milliseconds    = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_stats.total  += m_stats.milliseconds;
        m_stats.longest = (std::max)(m_stats.longest, m_stats.milliseconds);
        m_stats.sounds  = static_cast<u32>(d.played);
        m_stats.mostVoices = (std::max)(m_stats.mostVoices, m_stats.activeVoices);
        ++m_stats.frames;
    }
}
