#pragma once

#include <Acheron/Core/Types.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace acheron
{
    [[nodiscard]] std::string checkJobSystem();  // self-test, empty = passed

    // Worker threads for two kinds of work:
    //   enqueue      a task of its own (file IO, shader compiles): any length, in order, result in a future.
    //   parallelFor  a loop of the caller (T15.1): threads take chunks of it until none is left. The caller takes chunks
    //                too and waits only for chunks that are running, never for a worker to come free, so a frame doesn't
    //                stall behind long tasks. Free workers look for loops before tasks, the newest loop first. A loop
    //                allocates nothing and may run inside another one.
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

        // body(begin, end) for chunks of [0, count) of `chunk` items each. maxThreads counts the caller, 0 = all.
        // The first exception of a chunk stops the loop and is thrown here.
        template <typename Fn>
        void parallelFor(usize count, usize chunk, Fn&& body, u32 maxThreads = 0)
        {
            using Body = std::remove_reference_t<Fn>;
            run(count, chunk, [](void* p, usize b, usize e) { (*static_cast<Body*>(p))(b, e); },
                const_cast<void*>(static_cast<const void*>(std::addressof(body))), maxThreads);
        }

        // Threads for the loops of a frame, the main thread included (0 = automatic).
        void setFrameThreads(u32 n) noexcept { m_frameThreads = n; }
        [[nodiscard]] u32 frameThreads() const noexcept;
        [[nodiscard]] u32 workerCount() const noexcept { return static_cast<u32>(m_workers.size()); }

    private:
        using ChunkFn = void (*)(void*, usize, usize);

        struct Loop
        {
            ChunkFn fn{ nullptr };
            void* body{ nullptr };
            usize count{ 0 }, chunk{ 1 };
            std::atomic<usize> next{ 0 };
            u32 wanted{ 0 };                // workers that may still join (m_mutex)
            std::atomic<u32> inside{ 0 };   // workers in it; its last one lets the caller go
            std::exception_ptr error;       // m_mutex
        };

        void run(usize count, usize chunk, ChunkFn fn, void* body, u32 maxThreads);
        void work(Loop& loop);
        [[nodiscard]] Loop* openLoop() const noexcept;  // m_mutex held
        void workerLoop(std::stop_token st);

        std::vector<std::jthread> m_workers;
        std::deque<std::function<void()>> m_queue;
        std::vector<Loop*> m_loops;
        std::mutex m_mutex;
        std::condition_variable_any m_cv;
        std::condition_variable m_done;
        u32 m_frameThreads{ 0 };
        bool m_stopping{ false };
    };
}
