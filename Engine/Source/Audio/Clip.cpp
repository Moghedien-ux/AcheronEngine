#include <Acheron/Audio/Clip.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/Storage.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

namespace acheron::audio
{
    namespace fs = std::filesystem;

    namespace
    {
        // A sample is guessed from the two before it; what is left is stored as sign and three bits of a step that follows the signal.
        constexpr i32 kGuess[8][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 }, { 122, -60 }, { 126, -63 }, { 80, -20 }, { 104, -44 } };
        constexpr i32 kTurn[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
        constexpr i32 kSteps = 80;
        const std::array<i32, kSteps>& steps()
        {
            static const std::array<i32, kSteps> kTable = [] { std::array<i32, kSteps> t{}; for (i32 i = 0; i < kSteps; ++i) t[i] = static_cast<i32>(4.0 * std::pow(1.115, i) + 0.5) + i / 8; return t; }();
            return kTable;
        }
        i32 clamp16(i32 v) { return std::clamp(v, -32768, 32767); }

        struct State { i32 a, b, step; };  // the two samples before, and where in the steps
        i32 next(State& s, i32 filter, u32 code)
        {
            const i32 step = steps()[static_cast<usize>(s.step)];
            const i32 size = (step * static_cast<i32>(2 * (code & 7) + 1)) >> 3;
            const i32 v = clamp16((kGuess[filter][0] * s.a + kGuess[filter][1] * s.b) / 64 + ((code & 8) ? -size : size));
            s.b = s.a;
            s.a = v;
            s.step = std::clamp(s.step + kTurn[code & 7], 0, kSteps - 1);
            return v;
        }

        // Packs one channel of one block; returns its error.
        f64 packOne(const i16* in, u32 stride, State& s, i32 filter, u8* codes)
        {
            f64 error = 0;
            std::memset(codes, 0, kPackFrames / 2);
            for (u32 i = 0; i < kPackFrames; ++i)
            {
                const i32 want = in[i * stride], guess = (kGuess[filter][0] * s.a + kGuess[filter][1] * s.b) / 64;
                const i32 d = want - guess, step = steps()[static_cast<usize>(s.step)];
                const u32 code = static_cast<u32>((std::min)(std::abs(d) * 4 / step, 7)) | (d < 0 ? 8u : 0u);
                const f64 e = want - next(s, filter, code);
                error += e * e;
                codes[i / 2] |= static_cast<u8>(code << ((i & 1) * 4));
            }
            return error;
        }
    }

    std::vector<u8> packSound(const std::vector<i16>& samples, u32 channels)
    {
        const u64 frames = samples.size() / channels, blocks = (frames + kPackFrames - 1) / kPackFrames;
        std::vector<u8> out(blocks * kPackBytes * channels);
        std::vector<i16> last;
        std::vector<State> state(channels, State{ 0, 0, 20 });
        for (u64 b = 0; b < blocks; ++b)
        {
            const i16* in = samples.data() + b * kPackFrames * channels;
            if ((b + 1) * kPackFrames > frames)  // the last one is filled up with silence
            {
                last.assign(kPackFrames * channels, 0);
                std::copy(in, samples.data() + frames * channels, last.data());
                in = last.data();
            }
            for (u32 c = 0; c < channels; ++c)
            {
                u8* to = out.data() + (b * channels + c) * kPackBytes;
                u8 codes[kPackFrames / 2];
                f64 best = 1e300;
                State after{};
                for (i32 filter = 0; filter < 8; ++filter)
                    for (const i32 shift : { 0, -8, 8 })
                    {
                        State s = state[c];
                        s.step = std::clamp(s.step + shift, 0, kSteps - 1);
                        const i32 first = s.step;
                        const f64 e = packOne(in + c, channels, s, filter, codes);
                        if (e >= best) continue;
                        best = e;
                        after = s;
                        const i16 a = static_cast<i16>(state[c].a), bb = static_cast<i16>(state[c].b);
                        std::memcpy(to, &a, 2);
                        std::memcpy(to + 2, &bb, 2);
                        to[4] = static_cast<u8>(first);
                        to[5] = static_cast<u8>(filter);
                        std::memcpy(to + 8, codes, sizeof(codes));
                    }
                state[c] = after;
            }
        }
        return out;
    }

    void unpackBlock(const u8* block, u32 channels, i16* out)
    {
        for (u32 c = 0; c < channels; ++c)
        {
            const u8* from = block + c * kPackBytes;
            i16 a = 0, b = 0;
            std::memcpy(&a, from, 2);
            std::memcpy(&b, from + 2, 2);
            State s{ a, b, (std::min)(static_cast<i32>(from[4]), kSteps - 1) };
            const i32 filter = from[5] & 7;
            for (u32 i = 0; i < kPackFrames; ++i) out[i * channels + c] = static_cast<i16>(next(s, filter, (from[8 + i / 2] >> ((i & 1) * 4)) & 15u));
        }
    }

    SoundStream::SoundStream(std::shared_ptr<const StreamSource> source, u64 from, bool loop, u64 loopStart, u64 loopEnd)
        : m_source(std::move(source)), m_channels(m_source->channels), m_loop(loop), m_loopStart(loopStart), m_loopEnd(loopEnd), m_next(from),
          m_ring(kRing * m_source->channels), m_block(kPackFrames * m_source->channels)
    {
    }

    void SoundStream::pump()
    {
        const u64 end = m_loop ? m_loopEnd : m_source->frames;
        u64 written = m_written.load(std::memory_order_relaxed);
        while (written + kPackFrames <= m_read.load(std::memory_order_acquire) + kRing)
        {
            if (m_next >= end) { if (!m_loop || end <= m_loopStart) return; m_next = m_loopStart; }
            const u64 block = m_next / kPackFrames;
            if (block != m_blockIndex)
            {
                constexpr u64 kChunk = 16;
                const u64 size = static_cast<u64>(kPackBytes) * m_channels, first = block / kChunk * kChunk;
                if (first != m_chunkFirst)
                {
                    const u64 bytes = (std::min)(kChunk * size, m_source->bytes() - first * size);
                    m_chunk.assign(kChunk * size, 0);
                    if (!content::readStored(m_source->file, m_source->offset + first * size, bytes, m_chunk.data())) ACH_LOG_WARN("Audio", "Cannot read {}", m_source->file.filename().string());
                    m_chunkFirst = first;
                }
                unpackBlock(m_chunk.data() + (block - first) * size, m_channels, m_block.data());
                m_blockIndex = block;
            }
            const u64 at = m_next % kPackFrames, count = (std::min)(kPackFrames - at, end - m_next);
            for (u64 i = 0; i < count; ++i)
                for (u32 c = 0; c < m_channels; ++c) m_ring[((written + i) & (kRing - 1)) * m_channels + c] = m_block[(at + i) * m_channels + c];
            m_next += count;
            written += count;
            m_written.store(written, std::memory_order_release);
        }
    }

    // ---- files ----------------------------------------------------------------------------------------------------------
    namespace
    {
        bool readWav(const std::vector<u8>& bytes, SoundData& out, std::string& error)
        {
            const usize size = bytes.size();
            u16 format = 0, channels = 0, bits = 0;
            const u8* data = nullptr;
            usize dataSize = 0;
            for (usize at = 12; at + 8 <= size;)
            {
                u32 length = 0;
                std::memcpy(&length, bytes.data() + at + 4, 4);
                const usize have = (std::min)(static_cast<usize>(length), size - at - 8);  // some programs write a wrong length at the end
                const u8* chunk = bytes.data() + at + 8;
                if (std::memcmp(bytes.data() + at, "fmt ", 4) == 0 && have >= 16)
                {
                    std::memcpy(&format, chunk, 2);
                    std::memcpy(&channels, chunk + 2, 2);
                    std::memcpy(&out.rate, chunk + 4, 4);
                    std::memcpy(&bits, chunk + 14, 2);
                    if (format == 0xFFFE && have >= 26) std::memcpy(&format, chunk + 24, 2);
                }
                else if (std::memcmp(bytes.data() + at, "data", 4) == 0 && !data) { data = chunk; dataSize = have; }
                at += 8 + have + (have & 1);
            }
            const bool real = format == 3 && (bits == 32 || bits == 64), whole = format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
            if (!data || channels == 0 || channels > 32 || out.rate < 2000 || out.rate > 384000) { error = "the WAV file is damaged"; return false; }
            if (!real && !whole) { error = std::format("WAV format {} with {} bits is not known", format, bits); return false; }
            const u32 each = bits / 8u;
            const usize frames = dataSize / (static_cast<usize>(each) * channels);
            const auto one = [&](const u8* p) -> f32 {
                if (real) { if (bits == 64) { f64 v; std::memcpy(&v, p, 8); return static_cast<f32>(v); } f32 v; std::memcpy(&v, p, 4); return v; }
                if (bits == 8) return (static_cast<f32>(p[0]) - 128.0f) / 128.0f;
                if (bits == 16) { i16 v; std::memcpy(&v, p, 2); return static_cast<f32>(v) / 32768.0f; }
                i32 v = 0;
                std::memcpy(reinterpret_cast<u8*>(&v) + (4 - each), p, each);
                return static_cast<f32>(v) / 2147483648.0f; };
            out.channels = channels == 1 ? 1u : 2u;
            out.samples.resize(frames * out.channels);
            for (usize i = 0; i < frames; ++i)
                for (u32 c = 0; c < out.channels; ++c)
                {
                    // Of more than two channels the even ones go left, the odd ones right.
                    f32 sum = 0.0f;
                    u32 n = 0;
                    for (u32 k = c; k < channels; k += out.channels, ++n) sum += one(data + (i * channels + k) * each);
                    out.samples[i * out.channels + c] = static_cast<i16>(std::lround(std::clamp(sum / static_cast<f32>((std::max)(n, 1u)), -1.0f, 1.0f) * 32767.0f));
                }
            if (frames == 0) error = "the file is empty";
            return frames > 0;
        }

        // The decoders of Windows. Loaded when needed: Windows without its media pack does not have them.
        bool readMedia(const fs::path& file, SoundData& out, std::string& error)
        {
            using Microsoft::WRL::ComPtr;
            struct Media
            {
                HRESULT(WINAPI* startup)(ULONG, DWORD){ nullptr };
                HRESULT(WINAPI* type)(IMFMediaType**){ nullptr };
                HRESULT(WINAPI* reader)(LPCWSTR, IMFAttributes*, IMFSourceReader**){ nullptr };
                bool ok{ false };
                Media()
                {
                    const HMODULE plat = LoadLibraryW(L"mfplat.dll"), rw = LoadLibraryW(L"mfreadwrite.dll");
                    if (!plat || !rw) return;
                    startup = reinterpret_cast<decltype(startup)>(reinterpret_cast<void*>(GetProcAddress(plat, "MFStartup")));
                    type    = reinterpret_cast<decltype(type)>(reinterpret_cast<void*>(GetProcAddress(plat, "MFCreateMediaType")));
                    reader  = reinterpret_cast<decltype(reader)>(reinterpret_cast<void*>(GetProcAddress(rw, "MFCreateSourceReaderFromURL")));
                    ok = startup && type && reader && SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE));
                }
            };
            static Media media;
            if (!media.ok) { error = "this Windows has no decoders; use WAV"; return false; }
            (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            constexpr DWORD kStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
            ComPtr<IMFSourceReader> reader;
            ComPtr<IMFMediaType> want, got;
            if (FAILED(media.reader(fs::absolute(file).c_str(), nullptr, &reader)) || FAILED(media.type(&want))) { error = "Windows cannot read this file"; return false; }
            want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            if (FAILED(reader->SetCurrentMediaType(kStream, nullptr, want.Get())) || FAILED(reader->GetCurrentMediaType(kStream, &got))) { error = "Windows has no decoder for this file"; return false; }
            UINT32 channels = 0, rate = 0;
            (void)got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
            (void)got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
            if (channels == 0 || rate == 0) { error = "the file has no sound"; return false; }
            std::vector<i16> all;
            for (;;)
            {
                DWORD flags = 0;
                ComPtr<IMFSample> sample;
                if (FAILED(reader->ReadSample(kStream, 0, nullptr, &flags, nullptr, &sample)) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
                ComPtr<IMFMediaBuffer> buffer;
                BYTE* data = nullptr;
                DWORD length = 0;
                if (!sample || FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&data, nullptr, &length))) continue;
                const usize at = all.size();
                all.resize(at + length / 2);
                std::memcpy(all.data() + at, data, length / 2 * 2);
                buffer->Unlock();
            }
            out.rate = rate;
            out.channels = channels == 1 ? 1u : 2u;
            const usize frames = all.size() / channels;
            if (channels <= 2) { all.resize(frames * channels); out.samples = std::move(all); }
            else
            {
                out.samples.resize(frames * 2);
                for (usize i = 0; i < frames; ++i) for (u32 c = 0; c < 2; ++c) { i32 sum = 0, n = 0; for (u32 k = c; k < channels; k += 2, ++n) sum += all[i * channels + k]; out.samples[i * 2 + c] = static_cast<i16>(sum / (std::max)(n, 1)); }
            }
            if (frames == 0) error = "the file has no sound";
            return frames > 0;
        }

        struct CacheHead { u32 magic{ 0x31534341 }, version{ 1 }, channels{ 1 }, rate{ 48000 }; u64 frames{ 0 }; };  // "ACS1"
    }

    bool isSoundFile(const fs::path& file)
    {
        std::string e = file.extension().string();
        std::ranges::transform(e, e.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
        return e == ".wav" || e == ".mp3" || e == ".flac" || e == ".m4a" || e == ".wma" || e == ".aac";
    }

    bool readSoundFile(const fs::path& file, SoundData& out, std::string& error)
    {
        std::ifstream f(file, std::ios::binary | std::ios::ate);
        if (!f) { error = "there is no such file"; return false; }
        std::vector<u8> bytes(static_cast<usize>(f.tellg()));
        f.seekg(0);
        char head[12]{};
        f.read(head, 12);
        if (f.gcount() < 12) { error = "the file is damaged"; return false; }
        if (std::memcmp(head, "RIFF", 4) != 0 || std::memcmp(head + 8, "WAVE", 4) != 0) return readMedia(file, out, error);
        f.seekg(0);
        f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return readWav(bytes, out, error);
    }

    bool writeWav(const fs::path& file, const std::vector<i16>& samples, u32 channels, u32 rate)
    {
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        const u32 size = static_cast<u32>(samples.size() * 2);
        const auto put = [&](auto v) { f.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
        f.write("RIFF", 4); put(size + 36u); f.write("WAVEfmt ", 8); put(16u); put(static_cast<u16>(1)); put(static_cast<u16>(channels)); put(rate); put(rate * channels * 2u);
        put(static_cast<u16>(channels * 2)); put(static_cast<u16>(16)); f.write("data", 4); put(size);
        f.write(reinterpret_cast<const char*>(samples.data()), size);
        return static_cast<bool>(f);
    }

    u64 loadSoundClip(content::AssetDatabase& assets, const std::string& path, std::string* error)
    {
        const u64 known = content::AssetDatabase::idFromPath(path);
        if (assets.audioClip(known)) return known;
        std::string why;
        content::AudioClipAsset clip{};
        if (readSoundClip(assets.contentRoot(), path, clip, why)) return assets.addAudioClip(path, std::move(clip));
        if (why != "there is no such file") ACH_LOG_WARN("Audio", "{}: {}", path, why);
        if (error) *error = why;
        return 0;
    }

    bool readSoundClip(const std::string& contentRoot, const std::string& path, content::AudioClipAsset& clip, std::string& why)
    {
        const u64 known = content::AssetDatabase::idFromPath(path);
        const fs::path file = fs::path(contentRoot) / path;
        std::error_code ec;
        const u64 size = fs::file_size(file, ec);
        if (ec) { why = "there is no such file"; return false; }
        const i64 stamp = fs::last_write_time(file, ec).time_since_epoch().count();
        const u64 key[3] = { size, static_cast<u64>(stamp), 1 };
        const fs::path cache = content::derivedDataDirectory() / "Sounds" / std::format("{:016x}_{:016x}.achsnd", known, content::hashBytes(key, sizeof(key)));
        clip = {};
        clip.name = file.stem().string();
        const auto fromCache = [&] {
            std::ifstream f(cache, std::ios::binary);
            CacheHead h{}, want{};
            if (!f.read(reinterpret_cast<char*>(&h), sizeof(h)) || h.magic != want.magic || h.version != want.version || h.channels - 1 > 1 || h.frames == 0) return false;
            auto s = std::make_shared<StreamSource>(StreamSource{ cache, sizeof(h), h.frames, h.channels });
            if (fs::file_size(cache, ec) != sizeof(h) + s->bytes()) return false;
            clip.sampleRate = h.rate; clip.channels = h.channels; clip.frames = h.frames; clip.stream = std::move(s);
            return true; };
        if (!fromCache())
        {
            SoundData d;
            if (!readSoundFile(file, d, why)) return false;
            clip.sampleRate = d.rate;
            clip.channels   = d.channels;
            clip.frames     = d.samples.size() / d.channels;
            if (clip.durationSeconds() > kStreamSeconds)
            {
                const std::vector<u8> packed = packSound(d.samples, d.channels);
                fs::create_directories(cache.parent_path(), ec);
                const fs::path part = fs::path(cache).concat(".part");
                {
                    std::ofstream f(part, std::ios::binary | std::ios::trunc);
                    CacheHead h{};
                    h.channels = d.channels; h.rate = d.rate; h.frames = clip.frames;
                    f.write(reinterpret_cast<const char*>(&h), sizeof(h));
                    f.write(reinterpret_cast<const char*>(packed.data()), static_cast<std::streamsize>(packed.size()));
                }
                fs::rename(part, cache, ec);
                if (!fromCache()) clip.pcm16 = std::make_shared<const std::vector<i16>>(std::move(d.samples));  // the disk is full: it stays in memory
            }
            else clip.pcm16 = std::make_shared<const std::vector<i16>>(std::move(d.samples));
        }
        return true;
    }

    std::string checkClips()
    {
        // packing: what comes back is close, and every block alone is the same as in a row
        for (const u32 channels : { 1u, 2u })
        {
            std::vector<i16> in(10000 * channels);
            for (usize i = 0; i < in.size() / channels; ++i)
                for (u32 c = 0; c < channels; ++c)
                {
                    const f64 t = static_cast<f64>(i) / 48000.0;
                    in[i * channels + c] = static_cast<i16>((std::sin(t * 6.2831853 * (220 + 110 * c)) * 0.5 + std::sin(t * 6.2831853 * 1730) * 0.2 + std::sin(t * 6.2831853 * 5200) * 0.05) * 20000.0);
                }
            const std::vector<u8> packed = packSound(in, channels);
            if (packed.size() != 10ull * kPackBytes * channels) return "packing gives a wrong size";
            std::vector<i16> out(kPackFrames * channels * 10);
            for (u32 b = 0; b < 10; ++b) unpackBlock(packed.data() + static_cast<usize>(b) * kPackBytes * channels, channels, out.data() + static_cast<usize>(b) * kPackFrames * channels);
            f64 signal = 0, noise = 0;
            for (usize i = 0; i < in.size(); ++i) { signal += static_cast<f64>(in[i]) * in[i]; noise += (static_cast<f64>(in[i]) - out[i]) * (static_cast<f64>(in[i]) - out[i]); }
            const f64 db = 10.0 * std::log10(signal / (std::max)(noise, 1.0));
            if (db < 35.0) return std::format("packed sound has a noise {:.1f} dB below it, 35 are wanted", db);

            // a stream: through its loop, from the middle, against the unpacked blocks
            const fs::path file = fs::temp_directory_path() / std::format("acheron_clip_{}_{}.bin", channels, GetCurrentProcessId());
            { std::ofstream f(file, std::ios::binary); f.write("12345", 5); f.write(reinterpret_cast<const char*>(packed.data()), static_cast<std::streamsize>(packed.size())); }
            std::string wrong;
            {
                SoundStream s(std::make_shared<StreamSource>(StreamSource{ file, 5, 10000, channels }), 700, true, 300, 9001);
                u64 source = 700;
                for (u64 at = 0; at < 60000 && wrong.empty(); ++at, ++source)
                {
                    if (at >= s.written()) { s.done(at); s.pump(); }
                    if (source == 9001) source = 300;
                    if (at >= s.written() || s.sample(at, channels - 1) != out[source * channels + channels - 1]) wrong = std::format("a stream is wrong at {}", at);
                }
            }
            std::error_code ec;
            fs::remove(file, ec);
            if (!wrong.empty()) return wrong;
        }
        // WAV: written and read
        const fs::path file = fs::temp_directory_path() / std::format("acheron_wav_{}.wav", GetCurrentProcessId());
        std::vector<i16> in(2000);
        for (usize i = 0; i < in.size(); ++i) in[i] = static_cast<i16>((i * 7919) % 30000);
        SoundData back;
        std::string error;
        const bool ok = writeWav(file, in, 2, 44100) && readSoundFile(file, back, error);
        std::error_code ec;
        fs::remove(file, ec);
        if (!ok || back.channels != 2 || back.rate != 44100 || back.samples.size() != in.size()) return "a WAV file does not come back: " + error;
        for (usize i = 0; i < in.size(); ++i) if (std::abs(back.samples[i] - in[i]) > 1) return "a WAV file comes back with other samples";
        return {};
    }
}
