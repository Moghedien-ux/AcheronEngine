// T26.9: films through Media Foundation, loaded when needed (Windows without its media pack does not have it).
#include <Acheron/Render/Film.h>

#include <Acheron/Core/Logger.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <wrl/client.h>

namespace acheron::render
{
    namespace fs = std::filesystem;
    using Microsoft::WRL::ComPtr;

    namespace
    {
        constexpr f64 kTicks = 1e7;  // of 100 ns, in a second

        struct Media
        {
            HRESULT(WINAPI* startup)(ULONG, DWORD){ nullptr };
            HRESULT(WINAPI* type)(IMFMediaType**){ nullptr };
            HRESULT(WINAPI* attributes)(IMFAttributes**, UINT32){ nullptr };
            HRESULT(WINAPI* memory)(DWORD, IMFMediaBuffer**){ nullptr };
            HRESULT(WINAPI* sample)(IMFSample**){ nullptr };
            HRESULT(WINAPI* reader)(LPCWSTR, IMFAttributes*, IMFSourceReader**){ nullptr };
            HRESULT(WINAPI* writer)(LPCWSTR, IMFByteStream*, IMFAttributes*, IMFSinkWriter**){ nullptr };
            bool ok{ false };

            Media()
            {
                const HMODULE plat = LoadLibraryW(L"mfplat.dll"), rw = LoadLibraryW(L"mfreadwrite.dll");
                if (!plat || !rw) return;
                const auto get = [](HMODULE m, const char* name, auto& f) {
                    f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(m, name)));
                    return f != nullptr;
                };
                ok = get(plat, "MFStartup", startup) && get(plat, "MFCreateMediaType", type) && get(plat, "MFCreateAttributes", attributes) &&
                     get(plat, "MFCreateMemoryBuffer", memory) && get(plat, "MFCreateSample", sample) && get(rw, "MFCreateSourceReaderFromURL", reader) &&
                     get(rw, "MFCreateSinkWriterFromURL", writer) && SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE));
            }
        };
        const Media& media() { static const Media m; return m; }

        constexpr const char* kNoMedia = "this Windows has no media pack: films cannot be played";

        [[nodiscard]] u32 high(UINT64 v) { return static_cast<u32>(v >> 32); }
        [[nodiscard]] u32 low(UINT64 v) { return static_cast<u32>(v & 0xFFFFFFFFu); }
        [[nodiscard]] constexpr UINT64 pack(u32 a, u32 b) { return (static_cast<UINT64>(a) << 32) | b; }
    }

    bool isFilmFile(std::string_view path) noexcept
    {
        const auto ends = [path](std::string_view e) {
            if (path.size() <= e.size()) return false;
            for (usize i = 0; i < e.size(); ++i)
            {
                const char c = path[path.size() - e.size() + i];
                if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c) != e[i]) return false;
            }
            return true;
        };
        return ends(".mp4") || ends(".m4v") || ends(".mov") || ends(".wmv") || ends(".avi");
    }

    // ---- reading ------------------------------------------------------------------------------
    FilmReader::~FilmReader() { close(); }

    bool FilmReader::open(const fs::path& file, bool loop, std::string& error)
    {
        close();
        m_format = {};
        m_error.clear();
        m_open = m_stop = m_done = false;
        m_loop = loop;
        m_late = 0;
        if (!media().ok) { error = kNoMedia; return false; }
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) { error = "there is no such file"; return false; }
        m_thread = std::thread([this, file] { run(file); });
        {
            std::unique_lock lock(m_mutex);
            m_known.wait(lock, [this] { return m_open || m_done; });
            if (m_open) return true;
            error = m_error;
        }
        close();
        return false;
    }

    void FilmReader::close()
    {
        if (m_thread.joinable())
        {
            { std::scoped_lock lock(m_mutex); m_stop = true; }
            m_room.notify_all();
            m_thread.join();
        }
        m_ready.clear();
        m_spare.clear();
    }

    void FilmReader::setLoop(bool loop)
    {
        std::scoped_lock lock(m_mutex);
        m_loop = loop;
    }

    std::shared_ptr<const FilmPicture> FilmReader::take(f64 seconds)
    {
        std::shared_ptr<FilmPicture> best;
        {
            std::scoped_lock lock(m_mutex);
            while (!m_ready.empty() && m_ready.front()->at <= seconds + 5e-4)
            {
                if (best) ++m_late;
                best = std::move(m_ready.front());
                m_ready.pop_front();
            }
        }
        if (best) m_room.notify_one();
        return best;
    }

    bool FilmReader::ended() const
    {
        std::scoped_lock lock(m_mutex);
        return m_done && m_ready.empty();
    }

    std::string FilmReader::error() const
    {
        std::scoped_lock lock(m_mutex);
        return m_error;
    }

    void FilmReader::run(fs::path file)
    {
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        const auto finish = [&](std::string why) {
            {
                std::scoped_lock lock(m_mutex);
                if (!why.empty()) m_error = std::move(why);
                m_done = true;
            }
            m_known.notify_all();
        };
        {
            constexpr DWORD kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), kSound = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
            ComPtr<IMFAttributes> how;
            ComPtr<IMFSourceReader> reader;
            ComPtr<IMFMediaType> want;
            std::string wrong;
            if (FAILED(media().attributes(&how, 2)) || FAILED(media().type(&want))) wrong = kNoMedia;
            else
            {
                (void)how->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);  // its pictures would come back from the graphics card
                (void)want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                (void)want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                if (FAILED(media().reader(fs::absolute(file).c_str(), how.Get(), &reader))) wrong = "Windows cannot read this file";
                else if (FAILED(reader->SetCurrentMediaType(kVideo, nullptr, want.Get()))) wrong = "Windows has no decoder for this film (H.264 in .mp4 always works)";
            }

            FilmFormat format;
            u32 codedWidth = 0, codedHeight = 0, left = 0, top = 0;
            const auto learn = [&] {
                ComPtr<IMFMediaType> now;
                UINT64 v = 0;
                if (FAILED(reader->GetCurrentMediaType(kVideo, &now)) || FAILED(now->GetUINT64(MF_MT_FRAME_SIZE, &v))) return false;
                codedWidth = high(v); codedHeight = low(v);
                u32 w = codedWidth, h = codedHeight;
                left = top = 0;
                MFVideoArea area{};
                if (SUCCEEDED(now->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) && area.Area.cx > 0 && area.Area.cy > 0)
                {
                    left = static_cast<u32>((std::max)(area.OffsetX.value, static_cast<short>(0))) & ~1u;
                    top  = static_cast<u32>((std::max)(area.OffsetY.value, static_cast<short>(0))) & ~1u;
                    w = static_cast<u32>(area.Area.cx); h = static_cast<u32>(area.Area.cy);
                }
                if (left + w > codedWidth || top + h > codedHeight) { left = top = 0; w = codedWidth; h = codedHeight; }
                format.width = w & ~1u; format.height = h & ~1u;
                if (SUCCEEDED(now->GetUINT64(MF_MT_FRAME_RATE, &v)) && low(v) > 0) format.rate = static_cast<f32>(high(v)) / static_cast<f32>(low(v));
                UINT32 n = 0;
                format.hd = SUCCEEDED(now->GetUINT32(MF_MT_YUV_MATRIX, &n)) && n != 0 ? n != MFVideoTransferMatrix_BT601 : format.height >= 720;
                format.fullRange = SUCCEEDED(now->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &n)) && n == MFNominalRange_0_255;
                return format.width >= 2 && format.height >= 2 && format.width <= 8192 && format.height <= 8192;
            };
            if (wrong.empty() && !learn()) wrong = "the film has no pictures";
            if (wrong.empty())
            {
                (void)reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);  // the sound is read on its own (Audio/Clip.h)
                (void)reader->SetStreamSelection(kVideo, TRUE);
                ComPtr<IMFMediaType> sound;
                format.sound = SUCCEEDED(reader->GetNativeMediaType(kSound, 0, &sound));
                PROPVARIANT length;
                PropVariantInit(&length);
                if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &length)) && length.vt == VT_UI8)
                    format.seconds = static_cast<f64>(length.uhVal.QuadPart) / kTicks;
                PropVariantClear(&length);
            }

            u32 round = 0, inRound = 0;
            f64 begun = 0.0, last = 0.0;
            while (wrong.empty())
            {
                DWORD flags = 0;
                LONGLONG stamp = 0;
                ComPtr<IMFSample> sample;
                if (FAILED(reader->ReadSample(kVideo, 0, nullptr, &flags, &stamp, &sample)) || (flags & MF_SOURCE_READERF_ERROR)) { wrong = "the film is damaged"; break; }
                if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && !learn()) { wrong = "the film changes to a size that cannot be shown"; break; }
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
                {
                    bool again = false;
                    { std::scoped_lock lock(m_mutex); again = m_loop && !m_stop; }
                    if (!again || inRound == 0) { if (inRound == 0) wrong = "the film has no pictures"; break; }
                    begun += (std::max)(format.seconds, last + 1.0 / (std::max)(format.rate, 1.0f));
                    ++round;
                    inRound = 0;
                    PROPVARIANT start;
                    PropVariantInit(&start);
                    start.vt = VT_I8;
                    if (FAILED(reader->SetCurrentPosition(GUID_NULL, start))) { wrong = "the film cannot begin again"; break; }
                    continue;
                }
                if (!sample) continue;
                ComPtr<IMFMediaBuffer> buffer;
                BYTE* data = nullptr;
                DWORD size = 0;
                if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&data, nullptr, &size))) continue;
                // Rows lie as close as the size says; a decoder that rounds the height up leaves more bytes.
                const u32 w = format.width, h = format.height;
                const usize coded = static_cast<usize>(codedWidth) * codedHeight;
                if (size < coded + coded / 2) { buffer->Unlock(); wrong = "the film's pictures are smaller than it says"; break; }

                std::shared_ptr<FilmPicture> p;
                {
                    std::unique_lock lock(m_mutex);
                    m_room.wait(lock, [this] { return m_stop || m_ready.size() < kAhead; });
                    if (m_stop) { buffer->Unlock(); break; }
                    for (const auto& s : m_spare) if (s.use_count() == 1) { p = s; break; }
                    if (!p) { p = std::make_shared<FilmPicture>(); m_spare.push_back(p); }
                }
                p->bytes.resize(static_cast<usize>(w) * h * 3 / 2);
                for (u32 y = 0; y < h; ++y) std::memcpy(p->bytes.data() + static_cast<usize>(y) * w, data + static_cast<usize>(y + top) * codedWidth + left, w);
                for (u32 y = 0; y < h / 2; ++y)
                    std::memcpy(p->bytes.data() + static_cast<usize>(h + y) * w, data + coded + static_cast<usize>(y + top / 2) * codedWidth + left, w);
                buffer->Unlock();
                last = static_cast<f64>(stamp) / kTicks;
                p->at = begun + last;
                p->round = round;
                ++inRound;
                {
                    std::scoped_lock lock(m_mutex);
                    if (!m_open) { m_format = format; m_open = true; }
                    m_ready.push_back(std::move(p));
                }
                m_known.notify_all();
            }
            finish(std::move(wrong));
        }
        if (com) CoUninitialize();
    }

    // ---- writing ------------------------------------------------------------------------------
    struct FilmWriter::Impl
    {
        ComPtr<IMFSinkWriter> writer;
        DWORD pictures{ 0 }, sounds{ 0 };
        u32 width{ 0 }, height{ 0 }, rate{ 60 };
        u64 count{ 0 }, soundCount{ 0 };
        bool sound{ false }, failed{ false };

        bool put(DWORD stream, std::span<const u8> bytes, LONGLONG at, LONGLONG length)
        {
            ComPtr<IMFMediaBuffer> buffer;
            ComPtr<IMFSample> sample;
            BYTE* to = nullptr;
            const DWORD size = static_cast<DWORD>(bytes.size());
            if (FAILED(media().memory(size, &buffer)) || FAILED(media().sample(&sample)) || FAILED(buffer->Lock(&to, nullptr, nullptr))) return false;
            std::memcpy(to, bytes.data(), size);
            buffer->Unlock();
            return SUCCEEDED(buffer->SetCurrentLength(size)) && SUCCEEDED(sample->AddBuffer(buffer.Get())) && SUCCEEDED(sample->SetSampleTime(at)) &&
                   SUCCEEDED(sample->SetSampleDuration(length)) && SUCCEEDED(writer->WriteSample(stream, sample.Get()));
        }
    };

    FilmWriter::FilmWriter() = default;
    FilmWriter::~FilmWriter() { std::string e; (void)close(e); }

    bool FilmWriter::open(const fs::path& file, u32 width, u32 height, u32 rate, bool sound, std::string& error, u32 megabits)
    {
        m_impl.reset();
        width &= ~1u; height &= ~1u;
        rate = std::clamp(rate, 1u, 240u);
        if (!media().ok) { error = kNoMedia; return false; }
        if (width < 64 || height < 64 || width > 4096 || height > 2304) { error = "a film is 64 x 64 to 4096 x 2304 pixels large"; return false; }
        (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::error_code ec;
        if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
        auto w = std::make_unique<Impl>();
        w->width = width; w->height = height; w->rate = rate; w->sound = sound;
        ComPtr<IMFAttributes> how;
        if (FAILED(media().attributes(&how, 2))) { error = kNoMedia; return false; }
        (void)how->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
        if (FAILED(media().writer(fs::absolute(file).c_str(), nullptr, how.Get(), &w->writer))) { error = "the file cannot be written"; return false; }

        // About a tenth of a bit for each pixel looks good with what games show.
        const u32 bits = megabits > 0 ? megabits * 1000000u : static_cast<u32>(std::clamp(static_cast<f64>(width) * height * rate * 0.12, 1.0e6, 1.2e8));
        const auto picture = [&](const GUID& kind) {
            ComPtr<IMFMediaType> t;
            if (FAILED(media().type(&t))) return t;
            (void)t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            (void)t->SetGUID(MF_MT_SUBTYPE, kind);
            (void)t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            (void)t->SetUINT64(MF_MT_FRAME_SIZE, pack(width, height));
            (void)t->SetUINT64(MF_MT_FRAME_RATE, pack(rate, 1));
            (void)t->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, pack(1, 1));
            (void)t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
            (void)t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
            (void)t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
            (void)t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
            if (kind == MFVideoFormat_H264) (void)t->SetUINT32(MF_MT_AVG_BITRATE, bits);
            return t;
        };
        const auto audio = [&](const GUID& kind) {
            ComPtr<IMFMediaType> t;
            if (FAILED(media().type(&t))) return t;
            const bool aac = kind == MFAudioFormat_AAC;
            (void)t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            (void)t->SetGUID(MF_MT_SUBTYPE, kind);
            (void)t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            (void)t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
            (void)t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            (void)t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, aac ? 24000u : 192000u);
            if (!aac) (void)t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
            return t;
        };
        const auto h264 = picture(MFVideoFormat_H264), nv12 = picture(MFVideoFormat_NV12);
        if (!h264 || !nv12 || FAILED(w->writer->AddStream(h264.Get(), &w->pictures)) || FAILED(w->writer->SetInputMediaType(w->pictures, nv12.Get(), nullptr)))
        {
            error = "this Windows cannot write H.264";
            return false;
        }
        if (sound)
        {
            const auto aac = audio(MFAudioFormat_AAC), pcm = audio(MFAudioFormat_PCM);
            if (!aac || !pcm || FAILED(w->writer->AddStream(aac.Get(), &w->sounds)) || FAILED(w->writer->SetInputMediaType(w->sounds, pcm.Get(), nullptr)))
            {
                error = "this Windows cannot write AAC";
                return false;
            }
        }
        if (FAILED(w->writer->BeginWriting())) { error = "the film cannot be begun"; return false; }
        m_impl = std::move(w);
        return true;
    }

    bool FilmWriter::picture(std::span<const u8> rgba, u32 rowBytes)
    {
        if (!m_impl) return false;
        Impl& w = *m_impl;
        if (rowBytes == 0) rowBytes = w.width * 4;
        if (rgba.size() < static_cast<usize>(rowBytes) * (w.height - 1) + w.width * 4) { w.failed = true; return false; }
        std::vector<u8> out(static_cast<usize>(w.width) * w.height * 3 / 2);
        const auto byte = [](f32 v) { return static_cast<u8>(std::clamp(v + 0.5f, 0.0f, 255.0f)); };
        for (u32 y = 0; y < w.height; ++y)
        {
            const u8* s = rgba.data() + static_cast<usize>(y) * rowBytes;
            u8* d = out.data() + static_cast<usize>(y) * w.width;
            for (u32 x = 0; x < w.width; ++x, s += 4) d[x] = byte(16.0f + (0.2126f * s[0] + 0.7152f * s[1] + 0.0722f * s[2]) * (219.0f / 255.0f));
        }
        for (u32 y = 0; y < w.height / 2; ++y)
            for (u32 x = 0; x < w.width / 2; ++x)
            {
                f32 c[3]{};
                for (u32 j = 0; j < 2; ++j) for (u32 i = 0; i < 2; ++i)
                {
                    const u8* s = rgba.data() + static_cast<usize>(y * 2 + j) * rowBytes + static_cast<usize>(x * 2 + i) * 4;
                    for (u32 k = 0; k < 3; ++k) c[k] += s[k] * 0.25f;
                }
                const f32 l = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
                u8* d = out.data() + static_cast<usize>(w.height + y) * w.width + static_cast<usize>(x) * 2;
                d[0] = byte(128.0f + (c[2] - l) / 1.8556f * (224.0f / 255.0f));
                d[1] = byte(128.0f + (c[0] - l) / 1.5748f * (224.0f / 255.0f));
            }
        const f64 step = kTicks / w.rate;
        const LONGLONG at = std::llround(static_cast<f64>(w.count) * step);
        ++w.count;
        const bool ok = w.put(w.pictures, out, at, std::llround(static_cast<f64>(w.count) * step) - at);
        w.failed |= !ok;
        return ok;
    }

    bool FilmWriter::sound(std::span<const i16> stereo)
    {
        if (!m_impl || !m_impl->sound || stereo.size() < 2) return false;
        Impl& w = *m_impl;
        const usize frames = stereo.size() / 2;
        const LONGLONG at = std::llround(static_cast<f64>(w.soundCount) * kTicks / 48000.0);
        w.soundCount += frames;
        const bool ok = w.put(w.sounds, { reinterpret_cast<const u8*>(stereo.data()), frames * 4 }, at, std::llround(static_cast<f64>(frames) * kTicks / 48000.0));
        w.failed |= !ok;
        return ok;
    }

    bool FilmWriter::close(std::string& error)
    {
        if (!m_impl) return true;
        const bool ok = m_impl->count > 0 && SUCCEEDED(m_impl->writer->Finalize()) && !m_impl->failed;
        if (!ok) error = m_impl->count > 0 ? "the film could not be finished" : "the film has no pictures";
        m_impl.reset();
        return ok;
    }

    // ---- lines --------------------------------------------------------------------------------
    std::vector<FilmLine> readFilmLines(std::string_view srt)
    {
        std::vector<FilmLine> out;
        if (srt.starts_with("\xEF\xBB\xBF")) srt.remove_prefix(3);
        const auto time = [](std::string_view s, f64& t) {  // 00:01:02,345
            f64 part[4]{};
            usize n = 0;
            bool any = false;
            for (const char c : s)
            {
                if (c >= '0' && c <= '9') { part[n] = part[n] * 10.0 + (c - '0'); any = true; }
                else if ((c == ':' || c == ',' || c == '.') && any) { if (++n > 3) return false; any = false; }
                else if (c != ' ' && c != '\t') return false;
            }
            if (n != 3) return false;
            t = part[0] * 3600.0 + part[1] * 60.0 + part[2] + part[3] * 0.001;
            return true;
        };
        FilmLine now;
        bool in = false;
        while (!srt.empty())
        {
            const usize end = srt.find('\n');
            std::string_view line = srt.substr(0, end);
            srt.remove_prefix(end == std::string_view::npos ? srt.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            const usize arrow = line.find("-->");
            f64 a = 0, b = 0;
            if (arrow != std::string_view::npos && time(line.substr(0, arrow), a) && time(line.substr(arrow + 3), b) && b > a)
            {
                now = { a, b, {} };
                in = true;
            }
            else if (line.empty())
            {
                if (in && !now.text.empty()) out.push_back(std::move(now));
                in = false;
                now = {};
            }
            else if (in) { if (!now.text.empty()) now.text += '\n'; now.text += line; }
        }
        if (in && !now.text.empty()) out.push_back(std::move(now));
        std::ranges::stable_sort(out, {}, &FilmLine::from);
        return out;
    }

    // ---- self-test ----------------------------------------------------------------------------
    std::string checkFilms(std::string& report)
    {
        const auto lines = readFilmLines("1\r\n00:00:01,500 --> 00:00:03,000\r\nHello\r\nthere\r\n\r\n2\n00:01:00,000 --> 00:01:02,250\nBye\n");
        if (lines.size() != 2 || lines[0].text != "Hello\nthere" || std::abs(lines[0].from - 1.5) > 1e-6 || std::abs(lines[1].to - 62.25) > 1e-6) return "the lines of a film are read wrongly";
        if (!readFilmLines("00:00:03,000 --> 00:00:01,000\nx\n").empty()) return "a line that ends before it begins was taken";
        if (!media().ok) { report = "no media pack in this Windows, films were not tried"; return {}; }

        const fs::path file = fs::temp_directory_path() / std::format("acheron_film_{}.mp4", GetCurrentProcessId());
        struct Remove { const fs::path& f; ~Remove() { std::error_code ec; fs::remove(f, ec); } } remove{ file };
        constexpr u32 kW = 320, kH = 180, kRate = 30, kCount = 45;
        std::string error;
        FilmWriter writer;
        if (!writer.open(file, kW, kH, kRate, true, error, 4)) return "a film cannot be written: " + error;
        // Four fields of colour; a white bar travels over them, so every picture tells its own time.
        constexpr u8 kColours[4][3] = { { 200, 40, 40 }, { 40, 180, 60 }, { 50, 70, 210 }, { 128, 128, 128 } };
        std::vector<u8> rgba(kW * kH * 4);
        std::vector<i16> tone(48000 / kRate * 2);
        for (u32 n = 0; n < kCount; ++n)
        {
            for (u32 y = 0; y < kH; ++y) for (u32 x = 0; x < kW; ++x)
            {
                const u8* c = kColours[(y >= kH / 2 ? 2 : 0) + (x >= kW / 2 ? 1 : 0)];
                const bool bar = x / 6 == n && y >= 80 && y < 100;
                u8* d = &rgba[(static_cast<usize>(y) * kW + x) * 4];
                for (u32 k = 0; k < 3; ++k) d[k] = bar ? 255 : c[k];
                d[3] = 255;
            }
            for (usize i = 0; i < tone.size(); ++i) tone[i] = static_cast<i16>(6000.0 * std::sin(static_cast<f64>(n * tone.size() + i) / 2 * 440.0 * 6.2831853 / 48000.0));
            if (!writer.picture(rgba) || !writer.sound(tone)) return "a picture of a film was not taken";
        }
        if (!writer.close(error)) return error;

        FilmReader reader;
        if (reader.open(fs::path("no such film.mp4"), false, error)) return "a film that is not there was opened";
        if (!reader.open(file, true, error)) return "a film just written cannot be read: " + error;
        const FilmFormat f = reader.format();
        if (f.width != kW || f.height != kH || !f.sound || std::abs(f.rate - 30.0f) > 0.1f || std::abs(f.seconds - 1.5) > 0.1)
            return std::format("a film of 320 x 180, 30 pictures a second and 1.5 s is said to have {} x {}, {:.2f} and {:.2f} s, sound {}", f.width, f.height, f.rate, f.seconds, f.sound);
        f32 worst = 0.0f;
        u32 seen = 0, rounds = 0, wrongTime = 0;
        f64 last = -1.0;
        const auto begun = std::chrono::steady_clock::now();
        f64 clock = 0.0;
        u32 waited = 0;
        while (clock < 3.2 && std::chrono::steady_clock::now() - begun < std::chrono::seconds(20))
        {
            const auto p = reader.take(clock);
            if (!p)  // this test is faster than any clock: it waits for a picture that is due
            {
                if (!reader.error().empty()) return reader.error();
                if (clock > last + 0.9 / kRate && waited < 100) { ++waited; std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
                else { waited = 0; clock += 1.0 / 60.0; }
                continue;
            }
            waited = 0;
            if (p->at <= last) return "a film went backwards";
            last = p->at;
            rounds = p->round;
            ++seen;
            const f64 inRound = p->at - p->round * f.seconds;
            const u32 n = static_cast<u32>(std::llround(inRound * kRate));
            // The bar: the brightest column of its band.
            u32 at = 0, most = 0;
            for (u32 x = 0; x < kW / 6; ++x) { u32 sum = 0; for (u32 y = 84; y < 96; ++y) for (u32 i = 1; i < 5; ++i) sum += p->bytes[static_cast<usize>(y) * kW + x * 6 + i]; if (sum > most) { most = sum; at = x; } }
            wrongTime += at != n;
            for (u32 q = 0; q < 4; ++q)
            {
                const u32 x = (q & 1) ? 240 : 80, y = (q & 2) ? 150 : 30;
                const f32 l = (p->bytes[static_cast<usize>(y) * kW + x] - 16.0f) * (255.0f / 219.0f);
                const u8* uv = &p->bytes[static_cast<usize>(kH + y / 2) * kW + (x & ~1u)];
                const f32 u = (uv[0] - 128.0f) * (255.0f / 224.0f), v = (uv[1] - 128.0f) * (255.0f / 224.0f);
                const f32 c[3] = { l + 1.5748f * v, l - 0.1873f * u - 0.4681f * v, l + 1.8556f * u };
                for (u32 k = 0; k < 3; ++k) worst = (std::max)(worst, std::abs(c[k] - kColours[q][k]));
            }
            clock += 1.0 / 60.0;
        }
        if (rounds < 1 || seen < 60) return std::format("a film that begins again showed {} pictures in {} rounds", seen, rounds + 1);
        if (wrongTime > 0) return std::format("{} of {} pictures of a film came at the wrong time", wrongTime, seen);
        if (worst > 12.0f) return std::format("the colours of a film are off by {:.0f} of 255", worst);
        reader.close();
        report = std::format("{} pictures written and read again in {} rounds, each at its time, colours within {:.1f} of 255{}", seen, rounds + 1, worst, f.hd ? "" : ", BT.601 said");
        return {};
    }
}
