#pragma once

#include <Acheron/Gfx/GfxTypes.h>
#include <array>
#include <string>

namespace acheron::gfx
{
    class GfxDevice;
    class SwapChain;

    enum class LatencyMode : u8
    {
        Off = 0,   // the order before T15.6: input first, then the wait for the display
        Standard,  // wait first, read the input afterwards; up to two pictures queued
        Low,       // also starts the frame later: just before the GPU is free and, with vsync, just in time for its refresh
    };
    inline constexpr const char* kLatencyModeNames[] = { "Off", "Standard", "Low" };

    // The last kHistory frames. Times on the display come from DXGI and are missing when it does not report them.
    struct FrameTimingStats
    {
        u32 frames{ 0 };                                 // frames in the averages
        u32 shown{ 0 };                                  // of these, frames with a known time on the display
        f64 refreshHz{ 0.0 };
        f64 frameMs{ 0.0 }, frameDeviationMs{ 0.0 };     // from input to input
        f64 displayMs{ 0.0 }, displayDeviationMs{ 0.0 }; // from picture to picture on the display
        f64 latencyMs{ 0.0 }, latencyMaxMs{ 0.0 };       // from the input to the start of the scan-out that shows it
        f64 cpuMs{ 0.0 };                                // part 1: input to Present
        f64 gpuMs{ 0.0 };                                // part 2: Present to the end of the GPU work
        f64 queueMs{ 0.0 };                              // part 3: from there to the display
        f64 delayMs{ 0.0 };                              // how much later the low-latency mode starts the frame
    };

    // ---------------------------------------------------------------------------------
    // FramePacer (T15.6) — decides when a frame starts, and measures when it is seen.
    //
    //   pacer.waitForFrame();   // frame limit, display queue, GPU, low-latency delay
    //   window.update();        // read the input after every wait, so it is as new as possible
    //   pacer.inputSampled();
    //   ... device.beginFrame(), record, submit ...
    //   pacer.present();
    //   device.endFrame();
    // ---------------------------------------------------------------------------------
    class FramePacer : NonCopyable
    {
    public:
        FramePacer(GfxDevice& device, SwapChain& swapChain);
        ~FramePacer();

        // frameLimit in frames per second, 0 = none.
        void configure(LatencyMode mode, f32 frameLimit);
        [[nodiscard]] LatencyMode mode() const noexcept { return m_mode; }

        void waitForFrame();
        void inputSampled();
        void present();

        [[nodiscard]] FrameTimingStats stats() const;

    private:
        static constexpr u32 kHistory = 256;

        struct Frame
        {
            u64 index{ ~0ull };
            u32 presentId{ 0 };
            i64 input{ 0 }, present{ 0 }, gpuEnd{ 0 }, display{ 0 };  // performance counter; 0 = unknown
            f32 delayMs{ 0.0f };
            bool aimed{ false };     // started late for a refresh
        };

        void sleepUntil(i64 time);
        void collectDisplayTimes();
        [[nodiscard]] u32 syncInterval() const;  // refreshes per frame that match the frame limit, 0 = no match
        [[nodiscard]] i64 lateStart(i64 now);
        [[nodiscard]] f64 toMs(i64 ticks) const noexcept { return static_cast<f64>(ticks) * 1000.0 / m_ticksPerSecond; }

        GfxDevice& m_device;
        SwapChain& m_swapChain;
        LatencyMode m_mode{ LatencyMode::Standard };
        f32 m_limit{ 0.0f };
        f64 m_ticksPerSecond{ 1.0 };
        HANDLE m_timer{ nullptr };
        i64 m_nextFrame{ 0 };   // frame limit without vsync: when the next frame may start
        i64 m_input{ 0 };
        f32 m_delayMs{ 0.0f };
        bool m_aimed{ false };
        f64 m_marginMs{ 1.0 };  // spare time before the refresh; grows when a late start missed it
        u32 m_lastShown{ 0 };
        std::array<Frame, kHistory> m_frames{};
    };

    // One line for logs.
    [[nodiscard]] std::string describeTiming(const FramePacer& pacer);
}
