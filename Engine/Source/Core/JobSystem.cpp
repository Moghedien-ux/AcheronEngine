#include <Acheron/Core/JobSystem.h>
#include <algorithm>

namespace acheron
{
    JobSystem::JobSystem(u32 workerCount)
    {
        if (workerCount == 0)
        {
            const u32 hw = std::thread::hardware_concurrency();
            workerCount = (hw > 2) ? (hw - 1) : 1;
        }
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
    }

    void JobSystem::workerLoop(std::stop_token st)
    {
        while (!st.stop_requested())
        {
            std::function<void()> task;
            {
                std::unique_lock lock(m_mutex);
                m_cv.wait(lock, st, [this]() { return m_stopping || !m_queue.empty(); });
                if (m_stopping && m_queue.empty()) return;
                if (m_queue.empty()) continue;
                task = std::move(m_queue.front());
                m_queue.pop_front();
            }
            if (task) task();
        }
    }

    void JobSystem::parallelFor(usize count, usize minChunkSize, const std::function<void(usize, usize)>& body)
    {
        if (count == 0) return;
        const usize chunk = (std::max)(minChunkSize, usize{ 1 });
        if (count <= chunk || m_workers.empty())
        {
            body(0, count);
            return;
        }

        const usize totalTasks = (count + chunk - 1) / chunk;
        std::vector<std::future<void>> futures;
        futures.reserve(totalTasks > 1 ? totalTasks - 1 : 0);

        // Dispatch all chunks except the first to workers; execute first on calling thread
        for (usize t = 1; t < totalTasks; ++t)
        {
            const usize begin = t * chunk;
            const usize end = (std::min)(begin + chunk, count);
            futures.push_back(enqueue([&body, begin, end]() { body(begin, end); }));
        }

        body(0, (std::min)(chunk, count));

        for (auto& f : futures)
        {
            f.wait();
        }
    }
}
