#include <Acheron/Content/AsyncFileReader.h>
#include <Acheron/Core/Logger.h>
#include "StorageDirect.h"
#include <algorithm>
#include <fstream>
#include <map>
#include <memory>

namespace acheron::content
{
    // The DirectStorage side. Only the reader's thread touches it.
    struct AsyncFileReader::Direct
    {
        static constexpr u32 kReads      = 512;         // under way at most
        static constexpr u32 kQuickBytes = 256 * 1024;  // reads up to this size have a queue of their own

        struct Read
        {
            Request req;
            Result res;
            DirectRead direct;
            u32 status{ 0 };
        };

        gfx::ComPtr<IDStorageQueue1> queue[2];
        gfx::ComPtr<IDStorageStatusArray> status;
        HANDLE done{ nullptr };
        std::map<std::filesystem::path, DirectFile> files;
        std::deque<Read> reads[2];
        std::vector<u32> freeStatus;
        bool ready{ false };

        Direct()
        {
            IDStorageFactory* factory = storageFactory();
            if (!factory) return;
            done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            bool ok = done && SUCCEEDED(factory->CreateStatusArray(kReads, "Acheron reads", IID_PPV_ARGS(&status)));
            for (u32 i = 0; ok && i < 2; ++i)
            {
                DSTORAGE_QUEUE_DESC d{};
                d.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
                d.Capacity   = DSTORAGE_MAX_QUEUE_CAPACITY;
                d.Priority   = i == 0 ? DSTORAGE_PRIORITY_HIGH : DSTORAGE_PRIORITY_NORMAL;
                d.Name       = i == 0 ? "Acheron quick reads" : "Acheron large reads";
                ok = SUCCEEDED(factory->CreateQueue(&d, IID_PPV_ARGS(&queue[i])));
            }
            for (u32 i = kReads; i-- > 0;) freeStatus.push_back(i);
            ready = ok;
            if (!ok) ACH_LOG_WARN("Storage", "DirectStorage gave no queue: files are read without it.");
        }
        ~Direct()
        {
            for (auto& q : queue) if (q) q->Close();
            if (done) CloseHandle(done);
        }

        [[nodiscard]] bool idle() const noexcept { return reads[0].empty() && reads[1].empty(); }

        // False: nothing was started, the read has to go another way.
        bool start(const Request& req)
        {
            if (req.size == 0) return false;
            auto it = files.find(req.file);
            if (it == files.end())
            {
                DirectFile f;
                if (!f.open(req.file)) return false;
                it = files.emplace(req.file, std::move(f)).first;
            }
            if (!it->second.holds(req.offset, req.size)) return false;
            const u32 lane = req.size <= kQuickBytes ? 0u : 1u;
            Read& r = reads[lane].emplace_back();
            r.req      = req;
            r.res.user = req.user;
            r.res.data.resize(req.size);
            r.status = freeStatus.back();
            freeStatus.pop_back();

            r.direct.enqueue(*queue[lane].Get(), it->second, req.offset, req.size, r.res.data.data());
            queue[lane]->EnqueueStatus(status.Get(), r.status);
            queue[lane]->EnqueueSetEvent(done);
            return true;
        }
    };

    AsyncFileReader::AsyncFileReader()
    {
        m_wake   = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_thread = std::jthread([this](std::stop_token st) { loop(st); });
    }

    AsyncFileReader::~AsyncFileReader()
    {
        m_thread.request_stop();
        SetEvent(m_wake);
        if (m_thread.joinable()) m_thread.join();
        CloseHandle(m_wake);
    }

    u32 AsyncFileReader::openChannel()
    {
        std::scoped_lock lock(m_mutex);
        m_done.emplace_back();
        return static_cast<u32>(m_done.size() - 1);
    }

    void AsyncFileReader::request(u32 channel, u64 user, std::filesystem::path file, u64 offset, u32 size)
    {
        {
            std::scoped_lock lock(m_mutex);
            m_queue.push_back({ channel, user, std::move(file), offset, size, std::chrono::steady_clock::now() });
        }
        SetEvent(m_wake);
    }

    bool AsyncFileReader::poll(u32 channel, Result& out)
    {
        std::scoped_lock lock(m_mutex);
        auto& done = m_done[channel];
        if (done.empty()) return false;
        out = std::move(done.front());
        done.pop_front();
        return true;
    }

    void AsyncFileReader::releaseFiles()
    {
        m_release = true;
        SetEvent(m_wake);
        m_release.wait(true);
    }

    void AsyncFileReader::putBack(u32 channel, Result&& r)
    {
        std::scoped_lock lock(m_mutex);
        m_done[channel].push_front(std::move(r));
    }

    AsyncFileReader::Stats AsyncFileReader::stats() const
    {
        std::scoped_lock lock(m_mutex);
        return m_stats;
    }

    void AsyncFileReader::finish(const Request& req, Result&& res, bool direct, u64 diskBytes)
    {
        const f32 ms = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - req.at).count();
        std::scoped_lock lock(m_mutex);
        ++m_stats.reads;
        m_stats.directReads += direct ? 1 : 0;
        m_stats.bytes       += res.data.size();
        m_stats.diskBytes   += diskBytes;
        m_stats.latency.add(ms);
        m_done[req.channel].push_back(std::move(res));
    }

    void AsyncFileReader::loop(std::stop_token st)
    {
        SetThreadDescription(GetCurrentThread(), L"Acheron File Reader");
        std::unique_ptr<Direct> direct;
        std::ifstream plain;  // stays open while consecutive reads want the same plain file
        std::filesystem::path plainPath;
        std::deque<Request> todo;

        const auto readHere = [&](const Request& req) {
            Result res{};
            res.user = req.user;
            res.data.resize(req.size);
            u64 disk = req.size;
            if (plainPath != req.file)
            {
                plain = std::ifstream();
                plainPath.clear();
                bool damaged = false;
                if (!blockTable(req.file, &damaged) && !damaged)
                {
                    plain.open(req.file, std::ios::binary);
                    if (plain) plainPath = req.file;
                }
            }
            if (!plainPath.empty())
            {
                plain.clear();
                plain.seekg(static_cast<std::streamoff>(req.offset));
                plain.read(reinterpret_cast<char*>(res.data.data()), static_cast<std::streamsize>(req.size));
                res.ok = static_cast<bool>(plain);
            }
            else if (const auto t = blockTable(req.file))
            {
                res.ok = readStored(req.file, req.offset, req.size, res.data.data());
                if (res.ok && req.size > 0) disk = t->start[(req.offset + req.size - 1) / kStorageBlock + 1] - t->start[req.offset / kStorageBlock];
            }
            finish(req, std::move(res), false, disk);
        };

        // Files stay open for a moment after the last read: opening one takes DirectStorage longer than reading a tile.
        const auto letGo = [&] {
            if (direct) direct->files.clear();
            plain = std::ifstream();
            plainPath.clear();
        };
        for (;;)
        {
            // Finished reads, in the order they were started.
            if (direct)
                for (auto& lane : direct->reads)
                    while (!lane.empty() && direct->status->IsComplete(lane.front().status))
                    {
                        Direct::Read r = std::move(lane.front());
                        lane.pop_front();
                        const HRESULT hr = direct->status->GetHResult(r.status);
                        direct->freeStatus.push_back(r.status);
                        if (FAILED(hr))
                        {
                            ACH_LOG_WARN("Storage", "DirectStorage could not read '{}' ({:#x}); trying without it.", r.req.file.string(), static_cast<u32>(hr));
                            readHere(r.req);
                            continue;
                        }
                        r.direct.finish(r.res.data.data());
                        r.res.ok = true;
                        finish(r.req, std::move(r.res), true, r.direct.diskBytes);
                    }

            if (st.stop_requested())
            {
                if (!direct || direct->idle()) return;  // memory of the reads under way must live until they are done
                WaitForSingleObject(direct->done, 100);
                continue;
            }
            {
                std::scoped_lock lock(m_mutex);
                while (!m_queue.empty())
                {
                    todo.push_back(std::move(m_queue.front()));
                    m_queue.pop_front();
                }
            }

            const bool useDirect = this->direct();
            if (useDirect && !direct && !todo.empty()) direct = std::make_unique<Direct>();
            bool started = false;
            while (!todo.empty())
            {
                if (useDirect && direct->ready)
                {
                    if (direct->freeStatus.empty()) break;
                    if (direct->start(todo.front())) started = true;
                    else readHere(todo.front());
                    todo.pop_front();
                    continue;
                }
                readHere(todo.front());
                todo.pop_front();
                if (st.stop_requested()) break;
            }
            if (started)
            {
                for (auto& q : direct->queue) q->Submit();
                const u32 now = static_cast<u32>(direct->reads[0].size() + direct->reads[1].size());
                std::scoped_lock lock(m_mutex);
                m_stats.peakInFlight = (std::max)(m_stats.peakInFlight, now);
            }

            const bool busy = direct && !direct->idle();
            if (!busy && todo.empty() && m_release)
            {
                letGo();
                m_release = false;
                m_release.notify_all();
            }
            const HANDLE events[2] = { m_wake, direct ? direct->done : nullptr };
            const bool holds = !busy && (!plainPath.empty() || (direct && !direct->files.empty()));
            if (WaitForMultipleObjects(busy ? 2 : 1, events, FALSE, holds ? 2000u : INFINITE) == WAIT_TIMEOUT) letGo();
        }
    }
}
