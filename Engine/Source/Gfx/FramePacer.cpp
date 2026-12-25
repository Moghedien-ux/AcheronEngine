#include <Acheron/Gfx/FramePacer.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/GpuProfiler.h>
#include <Acheron/Gfx/SwapChain.h>
#include <Acheron/Core/Profiler.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::gfx
{
    namespace
    {
        i64 ticksNow()
        {
            LARGE_INTEGER t{};
            QueryPerformanceCounter(&t);
            return t.QuadPart;
        }

        struct Spread
        {
            f64 sum{ 0.0 }, squares{ 0.0 };
            u32 count{ 0 };
            void add(f64 v) { sum += v; squares += v * v; ++count; }
            [[nodiscard]] f64 mean() const { return count ? sum / count : 0.0; }
            [[nodiscard]] f64 deviation() const { return count ? std::sqrt((std::max)(squares / count - mean() * mean(), 0.0)) : 0.0; }
        };
    }

    FramePacer::FramePacer(GfxDevice& device, SwapChain& swapChain)
        : m_device(device), m_swapChain(swapChain)
    {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        m_ticksPerSecond = static_cast<f64>(f.QuadPart);
        m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }

    FramePacer::~FramePacer()
    {
        if (m_timer) CloseHandle(m_timer);
    }

    void FramePacer::configure(LatencyMode mode, f32 frameLimit)
    {
        m_mode  = mode;
        m_limit = frameLimit > 0.0f ? std::clamp(frameLimit, 10.0f, 1000.0f) : 0.0f;
    }

    void FramePacer::sleepUntil(i64 time)
    {
        // The timer is exact to about half a millisecond; the rest is spent spinning.
        const i64 spin  = static_cast<i64>(m_ticksPerSecond * 0.0006);
        const i64 sleep = time - spin - ticksNow();
        if (sleep > 0 && m_timer)
        {
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<i64>(static_cast<f64>(sleep) * 1.0e7 / m_ticksPerSecond);
            if (due.QuadPart < 0 && SetWaitableTimerEx(m_timer, &due, 0, nullptr, nullptr, nullptr, 0)) WaitForSingleObject(m_timer, 200);
        }
        while (ticksNow() < time) YieldProcessor();
    }

    u32 FramePacer::syncInterval() const
    {
        if (m_limit <= 0.0f) return 1;
        const f64 refreshes = m_swapChain.refreshRate() / m_limit;
        const f64 whole = std::round(refreshes);
        return whole >= 1.0 && whole <= 4.0 && std::abs(refreshes - whole) < 0.03 * whole ? static_cast<u32>(whole) : 0u;
    }

    // Low-latency mode. A frame that starts early only waits later: for the GPU, which is still busy with the frame before,
    // or for the refresh that shows it. So it waits here, before the input is read, and gets to both just in time.
    i64 FramePacer::lateStart(i64 now)
    {
        m_aimed = false;
        const u64 next = m_device.frameIndex();
        if (m_mode != LatencyMode::Low || next < 16) return now;
        const auto frame = [&](u64 i) -> const Frame* { const Frame& f = m_frames[i % kHistory]; return f.index == i ? &f : nullptr; };

        // CPU time up to Present, and GPU time after it, of the last frames.
        const Frame* finished = nullptr;  // the newest frame with a known end on the GPU
        const Frame* shown    = nullptr;  // the newest frame with a known time on the display
        i64 cpuMin = INT64_MAX, cpuMax = 0, gpuMin = INT64_MAX, gpuMax = 0;
        u32 known = 0;
        for (u64 i = next - 1; i > next - 16; --i)
        {
            const Frame* f = frame(i);
            const Frame* before = frame(i - 1);
            if (!f || !before) return now;
            if (!shown && f->display != 0) shown = f;
            if (f->gpuEnd == 0) continue;
            if (!finished) finished = f;
            if (before->gpuEnd == 0) continue;
            const i64 cpu = f->present - f->input, gpu = (std::max)(f->gpuEnd - (std::max)(f->present, before->gpuEnd), 0ll);
            cpuMin = (std::min)(cpuMin, cpu);
            cpuMax = (std::max)(cpuMax, cpu);
            gpuMin = (std::min)(gpuMin, gpu);
            gpuMax = (std::max)(gpuMax, gpu);
            ++known;
        }
        if (known < 8) return now;
        const f64 ms = m_ticksPerSecond * 0.001;

        // The GPU: when will it be done with the frame before this one? The shortest times, so that it never runs dry.
        i64 gpuFree = finished->gpuEnd;
        for (u64 i = finished->index + 1; i < next; ++i) gpuFree = (std::max)(gpuFree, frame(i)->present) + gpuMin;
        i64 start = (std::max)(now, gpuFree - cpuMin - static_cast<i64>(0.5 * ms));

        // The display: the refresh after the frame before this one. The longest times, so that it is not missed.
        if (const u32 interval = syncInterval(); m_swapChain.vsync() && interval > 0 && shown)
        {
            const f64 period  = m_ticksPerSecond * interval / m_swapChain.refreshRate();
            const i64 refresh = shown->display + static_cast<i64>(period * static_cast<f64>(next - shown->index));
            const i64 aim     = refresh - cpuMax - gpuMax - static_cast<i64>(m_marginMs * ms);
            if (aim > start)
            {
                start   = aim;
                m_aimed = true;
            }
        }
        return (std::min)(start, now + static_cast<i64>(50.0 * ms));
    }

    void FramePacer::waitForFrame()
    {
        if (m_limit > 0.0f && !(m_swapChain.vsync() && syncInterval() > 0))
        {
            ACH_PROFILE_SCOPE("Frame limit");
            const i64 period = static_cast<i64>(m_ticksPerSecond / m_limit);
            const i64 now    = ticksNow();
            if (m_nextFrame == 0 || now > m_nextFrame + period) m_nextFrame = now;  // first frame, or too late to catch up
            else sleepUntil(m_nextFrame);
            m_nextFrame += period;
        }
        else
        {
            m_nextFrame = 0;
        }
        {   // T17.5: swapchain throttling is a frame hitch with no other scope — attribute it
            ACH_PROFILE_SCOPE("Present wait");
            m_swapChain.waitForNextFrame();
        }
        {
            ACH_PROFILE_SCOPE("Begin frame (GPU wait)");
            m_device.waitForFrameSlot();
        }
        const i64 now = ticksNow(), start = lateStart(now);
        m_delayMs = static_cast<f32>(toMs(start - now));
        if (start > now)
        {
            ACH_PROFILE_SCOPE("Late start");
            sleepUntil(start);
        }
    }

    void FramePacer::inputSampled()
    {
        m_input = ticksNow();
    }

    void FramePacer::present()
    {
        const u64 index = m_device.frameIndex();
        Frame& f = m_frames[index % kHistory];
        f = Frame{ .index = index, .input = m_input, .delayMs = m_delayMs, .aimed = m_aimed };
        if (index >= kMaxFramesInFlight)  // the profiler has just read the frame that used this slot before
        {
            Frame& done = m_frames[(index - kMaxFramesInFlight) % kHistory];
            if (done.index == index - kMaxFramesInFlight) done.gpuEnd = m_device.profiler().queueEndTime(QueueType::Graphics);
        }
        f.present   = ticksNow();
        f.presentId = m_swapChain.present((std::max)(syncInterval(), 1u));
        collectDisplayTimes();
    }

    void FramePacer::collectDisplayTimes()
    {
        const SwapChain::Shown shown = m_swapChain.lastShown();
        if (shown.time == 0 || shown.presentId == m_lastShown) return;
        i64 before = 0;
        Frame* found = nullptr;
        for (Frame& f : m_frames)
        {
            if (f.index == ~0ull) continue;
            if (f.presentId == shown.presentId) found = &f;
            else if (f.presentId + 1 == shown.presentId) before = f.display;
        }
        m_lastShown = shown.presentId;
        if (!found || shown.time < found->input) return;
        found->display = shown.time;

        // A late start that missed its refresh leaves more time from now on. Trying less again takes minutes: a miss is visible.
        const f64 period = 1000.0 * (std::max)(syncInterval(), 1u) / m_swapChain.refreshRate();
        const f64 refresh = 1000.0 / m_swapChain.refreshRate();
        if (found->aimed && before > 0 && toMs(found->display - before) > period + 0.5 * refresh) m_marginMs = (std::min)(m_marginMs + 0.75, refresh * 2.0 + 2.0);
        else m_marginMs = (std::max)(m_marginMs - 0.0001, 1.0);
    }

    FrameTimingStats FramePacer::stats() const
    {
        FrameTimingStats s{};
        s.refreshHz = m_swapChain.refreshRate();
        Spread frame, display, latency, cpu, gpu, queue, delay;
        const u64 end = m_device.frameIndex();
        for (u64 i = end > kHistory ? end - kHistory : 0; i < end; ++i)
        {
            const Frame& f = m_frames[i % kHistory];
            if (f.index != i) continue;
            ++s.frames;
            delay.add(f.delayMs);
            const Frame* previous = i > 0 && m_frames[(i - 1) % kHistory].index == i - 1 ? &m_frames[(i - 1) % kHistory] : nullptr;
            if (previous) frame.add(toMs(f.input - previous->input));
            if (f.display == 0) continue;
            ++s.shown;
            if (previous && previous->display != 0) display.add(toMs(f.display - previous->display));
            const f64 total = toMs(f.display - f.input);
            latency.add(total);
            s.latencyMaxMs = (std::max)(s.latencyMaxMs, total);
            if (f.gpuEnd == 0) continue;
            const i64 done = (std::max)(f.gpuEnd, f.present);  // a short frame can be finished before Present
            cpu.add(toMs(f.present - f.input));
            gpu.add(toMs(done - f.present));
            queue.add(toMs(f.display - done));
        }
        s.frameMs   = frame.mean();
        s.displayMs = display.mean();
        s.latencyMs = latency.mean();
        s.cpuMs     = cpu.mean();
        s.gpuMs     = gpu.mean();
        s.queueMs   = queue.mean();
        s.delayMs   = delay.mean();
        s.frameDeviationMs   = frame.deviation();
        s.displayDeviationMs = display.deviation();
        return s;
    }

    std::string describeTiming(const FramePacer& pacer)
    {
        const FrameTimingStats t = pacer.stats();
        std::string s = std::format("Frame timing (last {} frames, latency mode {}): frame {:.2f} ms, deviation {:.3f} ms", t.frames,
            kLatencyModeNames[static_cast<u32>(pacer.mode())], t.frameMs, t.frameDeviationMs);
        if (t.shown > 0)
            s += std::format(" | display {:.0f} Hz, {} frames seen, {:.2f} ms apart, deviation {:.3f} ms | input to display {:.2f} ms (max {:.2f}) = CPU {:.2f} + GPU {:.2f} + waiting {:.2f}",
                t.refreshHz, t.shown, t.displayMs, t.displayDeviationMs, t.latencyMs, t.latencyMaxMs, t.cpuMs, t.gpuMs, t.queueMs);
        else s += " | the display reports no times";
        if (t.delayMs > 0.0) s += std::format(" | starts {:.2f} ms late", t.delayMs);
        return s;
    }
}
