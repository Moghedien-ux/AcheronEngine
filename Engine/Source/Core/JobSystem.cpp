#include <Acheron/Core/JobSystem.h>
#include <algorithm>
#include <chrono>
#include <intrin.h>
#include <stdexcept>

namespace acheron
{
    namespace
    {
        constexpr u32 kFrameThreads = 8;    // more bring little: the work of a frame is short, and the driver needs cores too
        constexpr u32 kSpins        = 2000; // ~50 us; sleeping and waking takes as long
    }

    JobSystem::JobSystem(u32 workerCount)
    {
        if (workerCount == 0)
        {
            const u32 hw = std::thread::hardware_concurrency();
            workerCount = (hw > 2) ? (hw - 1) : 1;
        }
        m_loops.reserve(16);
        m_workers.reserve(workerCount);
        for (u32 i = 0; i < workerCount; ++i)
        {
            m_workers.emplace_back([this](std::stop_token st) { workerLoop(st); });
        }
    }

    JobSystem::~JobSystem()
    {
        {
            std::scoped_lock lock(m_mutex);
            m_stopping = true;
        }
        for (auto& w : m_workers)
        {
            w.request_stop();
        }
        m_cv.notify_all();
        m_workers.clear();  // waits for them: they still use the lock and the queue, which go before m_workers would
    }

    u32 JobSystem::frameThreads() const noexcept
    {
        return (std::min)(m_frameThreads ? m_frameThreads : kFrameThreads, workerCount() + 1);
    }

    JobSystem::Loop* JobSystem::openLoop() const noexcept
    {
        for (auto it = m_loops.rbegin(); it != m_loops.rend(); ++it)
        {
            if ((*it)->wanted > 0 && (*it)->next.load(std::memory_order_relaxed) < (*it)->count) return *it;
        }
        return nullptr;
    }

    void JobSystem::workerLoop(std::stop_token st)
    {
        while (!st.stop_requested())
        {
            std::function<void()> task;
            Loop* loop = nullptr;
            {
                std::unique_lock lock(m_mutex);
                m_cv.wait(lock, st, [&]() { loop = openLoop(); return m_stopping || loop || !m_queue.empty(); });
                if (loop)
                {
                    --loop->wanted;
                    loop->inside.fetch_add(1, std::memory_order_relaxed);
                }
                else if (!m_queue.empty())
                {
                    task = std::move(m_queue.front());
                    m_queue.pop_front();
                }
                else if (m_stopping) return;
                else continue;
            }
            if (loop)
            {
                work(*loop);
                bool last = false;
                {
                    std::scoped_lock lock(m_mutex);
                    last = loop->inside.fetch_sub(1, std::memory_order_release) == 1;  // from here on the loop may be gone
                }
                if (last) m_done.notify_all();
            }
            else if (task) task();
        }
    }

    void JobSystem::work(Loop& loop)
    {
        for (;;)
        {
            const usize begin = loop.next.fetch_add(loop.chunk, std::memory_order_relaxed);
            if (begin >= loop.count) return;
            try
            {
                loop.fn(loop.body, begin, (std::min)(begin + loop.chunk, loop.count));
            }
            catch (...)
            {
                std::scoped_lock lock(m_mutex);
                if (!loop.error) loop.error = std::current_exception();
                loop.next.store(loop.count, std::memory_order_relaxed);
            }
        }
    }

    void JobSystem::run(usize count, usize chunk, ChunkFn fn, void* body, u32 maxThreads)
    {
        if (count == 0) return;
        chunk = (std::max)(chunk, usize{ 1 });
        const usize chunks  = (count + chunk - 1) / chunk;
        const usize threads = (std::min)({ chunks, m_workers.size() + 1, maxThreads ? static_cast<usize>(maxThreads) : chunks });
        if (threads <= 1)
        {
            fn(body, 0, count);
            return;
        }

        Loop loop;
        loop.fn     = fn;
        loop.body   = body;
        loop.count  = count;
        loop.chunk  = chunk;
        loop.wanted = static_cast<u32>(threads - 1);
        {
            std::scoped_lock lock(m_mutex);
            m_loops.push_back(&loop);
        }
        for (usize i = 1; i < threads; ++i) m_cv.notify_one();

        work(loop);
        {
            std::scoped_lock lock(m_mutex);
            std::erase(m_loops, &loop);     // nobody joins any more
        }
        for (u32 i = 0; i < kSpins && loop.inside.load(std::memory_order_acquire) != 0; ++i) _mm_pause();
        if (loop.inside.load(std::memory_order_acquire) != 0)
        {
            std::unique_lock lock(m_mutex);
            m_done.wait(lock, [&] { return loop.inside.load(std::memory_order_acquire) == 0; });
        }
        if (loop.error) std::rethrow_exception(loop.error);
    }

    std::string checkJobSystem()
    {
        // Going away while its workers wake up or fall asleep: hangs or crashes when it does not wait for them first.
        for (u32 i = 0; i < 40; ++i)
        {
            JobSystem brief(16);
            if (i & 1) brief.parallelFor(16, 1, [](usize, usize) {});
        }

        JobSystem jobs(5);
        // Every item once, whatever the sizes, also from inside another loop.
        for (const usize count : { usize{ 1 }, usize{ 7 }, usize{ 1000 }, usize{ 20011 } })
        {
            for (const usize chunk : { usize{ 1 }, usize{ 64 }, usize{ 5000 } })
            {
                std::vector<std::atomic<u32>> seen(count);
                jobs.parallelFor(count, chunk, [&](usize b, usize e) { for (usize i = b; i < e; ++i) seen[i].fetch_add(1); });
                for (const auto& s : seen) if (s.load() != 1) return "a loop missed or repeated an item";
            }
        }
        std::atomic<u32> inner{ 0 };
        jobs.parallelFor(40, 1, [&](usize, usize) { jobs.parallelFor(100, 3, [&](usize b, usize e) { inner.fetch_add(static_cast<u32>(e - b)); }); });
        if (inner.load() != 4000) return "a loop inside a loop lost items";

        std::atomic<u32> now{ 0 }, most{ 0 };
        jobs.parallelFor(200, 1, [&](usize, usize) {
            const u32 n = now.fetch_add(1) + 1;
            for (u32 m = most.load(); n > m && !most.compare_exchange_weak(m, n);) {}
            std::this_thread::sleep_for(std::chrono::microseconds(50));
            now.fetch_sub(1);
        }, 3);
        if (most.load() > 3) return "a loop took more threads than allowed";

        // Every worker busy with a long task: the loop must not wait for them.
        std::promise<void> release;
        std::shared_future<void> released = release.get_future().share();
        std::vector<std::future<bool>> tasks;
        for (u32 i = 0; i < jobs.workerCount(); ++i)
            tasks.push_back(jobs.enqueue([released] { return released.wait_for(std::chrono::seconds(5)) == std::future_status::ready; }));
        std::atomic<u32> done{ 0 };  // a worker that has not started its task yet may help
        jobs.parallelFor(100, 1, [&](usize b, usize e) { done.fetch_add(static_cast<u32>(e - b)); });
        release.set_value();
        bool inTime = true;
        for (auto& t : tasks) inTime = t.get() && inTime;
        if (done.load() != 100 || !inTime) return "a loop waited for busy workers";

        try
        {
            jobs.parallelFor(100, 1, [](usize b, usize) { if (b == 37) throw std::runtime_error("x"); });
            return "an exception got lost";
        }
        catch (const std::runtime_error&) {}
        return {};
    }
}
