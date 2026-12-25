#pragma once
// Background file reads shared by the streamers (textures T2, cluster pages T10.5), one result queue per client
// ("channel"). A thread of its own hands the reads to DirectStorage (T15.2): many are under way at the same time, blocks
// of a packed file are unpacked by its workers, and reads up to 256 KiB (tiles, pages) overtake whole mips. Results of
// one size class arrive in order. Without DirectStorage the thread does the reads itself, one after the other.

#include <Acheron/Content/Storage.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

namespace acheron::content
{
    class AsyncFileReader : NonCopyable
    {
    public:
        struct Result
        {
            u64 user{ 0 };          // the request's tag
            std::vector<u8> data;
            bool ok{ false };
        };
        struct Stats
        {
            u64 reads{ 0 }, directReads{ 0 };
            u64 bytes{ 0 }, diskBytes{ 0 };  // what the clients got, what came from the file
            u32 peakInFlight{ 0 };
            LatencyHistogram latency;        // from request() until the result lies ready
        };

        AsyncFileReader();
        ~AsyncFileReader();

        [[nodiscard]] u32 openChannel();
        void request(u32 channel, u64 user, std::filesystem::path file, u64 offset, u32 size);
        bool poll(u32 channel, Result& out);      // next finished read, false when there is none
        void releaseFiles();                      // waits until no file is held open: one of them is about to be written again
        void putBack(u32 channel, Result&& r);    // return a result to the front (no room to use it yet)

        void setDirect(bool on) noexcept { m_direct = on; }  // off = --no-direct-storage; takes effect with the next read
        [[nodiscard]] bool direct() const noexcept { return m_direct && storageAvailable(); }
        [[nodiscard]] Stats stats() const;

    private:
        struct Request
        {
            u32 channel{ 0 };
            u64 user{ 0 };
            std::filesystem::path file;
            u64 offset{ 0 };
            u32 size{ 0 };
            std::chrono::steady_clock::time_point at;
        };
        struct Direct;
        void loop(std::stop_token st);
        void finish(const Request& req, Result&& res, bool direct, u64 diskBytes);

        mutable std::mutex m_mutex;
        std::deque<Request> m_queue;
        std::deque<std::deque<Result>> m_done;  // per channel
        Stats m_stats;
        std::atomic<bool> m_direct{ true };
        std::atomic<bool> m_release{ false };
        void* m_wake{ nullptr };                // event: something was asked for
        std::jthread m_thread;
    };
}
