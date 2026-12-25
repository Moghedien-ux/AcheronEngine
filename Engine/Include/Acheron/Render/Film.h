#pragma once
// T26.9: films. Read and written with the decoders that Windows brings along (Media Foundation): H.264 in .mp4 everywhere,
// what else this Windows knows besides (.wmv, .mov, HEVC where it is installed).
#include <Acheron/Core/Types.h>

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace acheron::render
{
    [[nodiscard]] bool isFilmFile(std::string_view path) noexcept;

    // One picture as the decoder leaves it: brightness for every pixel, two colour differences for every four (NV12). No gaps between rows.
    struct FilmPicture
    {
        std::vector<u8> bytes;  // width * height, then width * height / 2
        f64 at{ 0.0 };          // s since the start of the film
        u32 round{ 0 };         // how often the film had begun again before
    };

    struct FilmFormat
    {
        u32 width{ 0 }, height{ 0 };  // even
        f64 seconds{ 0.0 };           // 0 = unknown
        f32 rate{ 0.0f };             // pictures per second
        bool sound{ false };
        bool hd{ true };              // BT.709 colours, else BT.601
        bool fullRange{ false };      // 0..255 instead of 16..235
    };

    // Reads ahead on a thread of its own: at most kAhead pictures wait.
    class FilmReader
    {
    public:
        static constexpr usize kAhead = 6;
        FilmReader() = default;
        ~FilmReader();
        FilmReader(const FilmReader&) = delete;
        FilmReader& operator=(const FilmReader&) = delete;

        bool open(const std::filesystem::path& file, bool loop, std::string& error);  // waits until the format is known
        void close();
        [[nodiscard]] bool isOpen() const noexcept { return m_thread.joinable(); }
        [[nodiscard]] const FilmFormat& format() const noexcept { return m_format; }

        // The picture to show at `seconds` since the film was opened; those before it are dropped. Null: none that is newer than the
        // last one given out (it stays on the screen), or the decoder is late.
        [[nodiscard]] std::shared_ptr<const FilmPicture> take(f64 seconds);
        [[nodiscard]] bool ended() const;  // the last picture was given out, and it does not begin again
        [[nodiscard]] std::string error() const;
        [[nodiscard]] u32 late() const noexcept { return m_late; }  // pictures dropped because their time had passed
        void setLoop(bool loop);

    private:
        void run(std::filesystem::path file);
        std::thread m_thread;
        mutable std::mutex m_mutex;
        std::condition_variable m_room, m_known;
        std::deque<std::shared_ptr<FilmPicture>> m_ready;
        std::vector<std::shared_ptr<FilmPicture>> m_spare;
        FilmFormat m_format;
        std::string m_error;
        bool m_open{ false }, m_stop{ false }, m_loop{ false }, m_done{ false };
        u32 m_late{ 0 };
    };

    // Writes H.264 and AAC into an .mp4. Pictures are RGBA, 8 bits, as they are on the screen; sound is 48 kHz stereo.
    class FilmWriter
    {
    public:
        FilmWriter();
        ~FilmWriter();
        bool open(const std::filesystem::path& file, u32 width, u32 height, u32 rate, bool sound, std::string& error, u32 megabits = 0);
        bool picture(std::span<const u8> rgba, u32 rowBytes = 0);
        bool sound(std::span<const i16> stereo);
        bool close(std::string& error);

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };

    // Lines of an .srt file: numbers, times and text.
    struct FilmLine { f64 from{ 0.0 }, to{ 0.0 }; std::string text; };
    [[nodiscard]] std::vector<FilmLine> readFilmLines(std::string_view srt);

    [[nodiscard]] std::string checkFilms(std::string& report);  // self-test, empty = passed
}
