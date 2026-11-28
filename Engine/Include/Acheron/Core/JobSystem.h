#pragma once

#include <Acheron/Core/Types.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

namespace acheron
{
    class JobSystem final : NonCopyable
    {
    public:
        explicit JobSystem(u32 workerCount = 0);
        ~JobSystem();

        template <typename Fn>
        auto enqueue(Fn&& fn) -> std::future<std::invoke_result_t<Fn>>
        {
            using Ret = std::invoke_result_t<Fn>;
            auto task = std::make_shared<std::packaged_task<Ret()>>(std::forward<Fn>(fn));
            auto fut = task->get_future();
            {
                std::scoped_lock lock(m_mutex);
                m_queue.emplace_back([task]() { (*task)(); });
            }
            m_cv.notify_one();
            return fut;
        }

        // Parallel-for helper splitting [0, count) across workers + calling thread
        void parallelFor(usize count, usize minChunkSize, const std::function<void(usize begin, usize end)>& body);

        [[nodiscard]] u32 workerCount() const noexcept { return static_cast<u32>(m_workers.size()); }

    private:
        void workerLoop(std::stop_token st);

        std::vector<std::jthread> m_workers;
        std::deque<std::function<void()>> m_queue;
        std::mutex m_mutex;
        std::condition_variable_any m_cv;
        bool m_stopping{ false };
    };
}
