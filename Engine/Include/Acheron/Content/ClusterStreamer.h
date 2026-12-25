#pragma once

#include <Acheron/Content/AsyncFileReader.h>
#include <Acheron/Content/ClusterPages.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <array>
#include <deque>
#include <filesystem>
#include <span>
#include <vector>

namespace acheron::content
{
    struct ClusterStreamingSettings
    {
        bool streaming{ true };        // off: the pool holds every page
        u32 budgetMB{ 256 };           // page pool size (VRAM), at most 2048
        u32 uploadMBPerFrame{ 16 };    // copy-queue upload limit per frame
        u32 keepFrames{ 60 };          // a page may be replaced by a less important one after this many frames without a request
    };

    struct ClusterStreamingStats
    {
        u32 meshes{ 0 }, pages{ 0 }, rootPages{ 0 }, residentPages{ 0 }, poolPages{ 0 }, usedSlots{ 0 };
        u32 requestedPages{ 0 }, missingPages{ 0 };  // by the last feedback: all refined groups / those not resident
        u32 missingOnScreen{ 0 };                    // missing and in the camera frustum
        u32 inFlight{ 0 };                           // reads + copies
        u32 violations{ 0 };                         // resident pages without their dependencies (must stay 0)
        u64 pagesLoaded{ 0 }, pagesEvicted{ 0 }, bytesUploaded{ 0 };
        u64 poolBytes{ 0 }, totalBytes{ 0 };
        u32 peakUsedSlots{ 0 };
        LatencyHistogram latency;                    // T15.2: from the first frame that misses a page on screen until it is drawn
        f64 cpuMs{ 0 };                              // average time of update(), without pool rebuilds
    };

    // ---------------------------------------------------------------------------------
    // ClusterStreamer (T10.5) — GPU-feedback-driven streaming of cluster pages.
    //
    //  * One fixed pool buffer of 128 KiB slots. The page table (slot per page, or
    //    kInvalidIndex) is uploaded every frame, so a frame always sees one consistent
    //    set of resident pages.
    //  * ClusterLodSelectCS writes, per page, the importance of the most important group it
    //    wants to refine (projected error, on-screen first). Missing groups are not refined:
    //    the coarser clusters made from them are drawn until the page is there.
    //  * Pages are read on the shared IO thread and copied on the COPY queue from a staging
    //    buffer; a page becomes visible once its copy is done and its dependencies are
    //    resident. Rendering never waits.
    //  * When the pool is full, the least recently requested page that nothing depends on
    //    is replaced; among requested pages, a clearly less important one. Its slot is reused
    //    only when no frame in flight can read it any more.
    //  * Root pages stay resident (a copy is kept in system memory to refill a new pool).
    // ---------------------------------------------------------------------------------
    class ClusterStreamer : NonCopyable
    {
    public:
        ClusterStreamer(gfx::GfxDevice& device, AsyncFileReader& io);
        ~ClusterStreamer();

        // Registers the pages of a mesh stored at `pagesOffset` in `file`. Returns its first global page, or
        // kInvalidIndex. `meshKey` comes back in changes().
        u32 add(u64 meshKey, const ClusterPageSet& set, const std::filesystem::path& file, u64 pagesOffset);

        // Once per frame after GfxDevice::beginFrame, before GPU work is recorded.
        void update();

        [[nodiscard]] bool active() const noexcept { return !m_pages.empty() && m_pool.isValid(); }
        [[nodiscard]] u32 pageCount() const noexcept { return static_cast<u32>(m_pages.size()); }
        [[nodiscard]] u32 poolSrv() const noexcept { return m_pool.isValid() ? m_device.get(m_pool).srv : kInvalidIndex; }
        [[nodiscard]] u32 tableSrv() const noexcept { return m_tableSrv; }  // StructuredBuffer<uint>, valid after update()
        [[nodiscard]] bool resident(u32 page) const noexcept { return m_pages[page].state == State::Resident; }

        // Raw u32 per page, cleared and written by the renderer, then copied to the readback.
        [[nodiscard]] gfx::BufferHandle feedbackBuffer() const noexcept { return m_feedback; }
        [[nodiscard]] gfx::BufferHandle feedbackReadback(u32 frameSlot) const noexcept { return m_feedbackReadback[frameSlot]; }
        void markFeedbackWritten(u32 frameSlot) noexcept { m_feedbackPending[frameSlot] = true; }

        // Pages that became resident or were evicted in the last update(): cached shadows of that region are stale
        // where the shadow cut allows less error than maxError.
        struct Change
        {
            u64 meshKey{ 0 };
            Vec4 sphere{};
            f32 maxError{ 0 };
        };
        [[nodiscard]] std::span<const Change> changes() const noexcept { return m_changes; }

        [[nodiscard]] ClusterStreamingSettings& settings() noexcept { return m_settings; }
        [[nodiscard]] const ClusterStreamingStats& stats() const noexcept { return m_stats; }

        // Importance written by the shader (ClusterLod.hlsl PagePriority).
        static constexpr u32 kPriorityOnScreen = 1024;

    private:
        static constexpr u32 kStagingPages = 256;   // 32 MiB
        static constexpr u32 kMaxInFlight  = 128;   // reads + copies
        static constexpr u32 kPriorityStep = 16;    // half an octave of projected error

        enum class State : u8 { Absent, Reading, Copying, Loaded, Resident };  // Loaded: copied, waits for dependencies

        struct Page
        {
            Vec4 sphere{};
            f32 maxError{ 0 };
            u32 mesh{ 0 };
            u32 firstDependency{ 0 }, dependencyCount{ 0 };
            u32 slot{ kInvalidIndex };
            u32 children{ 0 };          // pages in any state but Absent that depend on this one
            u32 priority{ 0 };          // from the latest feedback (0 = not requested)
            u64 lastRequest{ 0 };
            u64 blockedUntil{ 0 };
            State state{ State::Absent };
            u32 wantedMs{ 0 };          // since when it is missing on screen (0 = it isn't)
            bool root{ false };
        };
        struct Mesh
        {
            u64 key{ 0 };
            std::filesystem::path file;
            u64 offset{ 0 };
            u32 firstPage{ 0 }, pageCount{ 0 }, rootPages{ 0 };
            std::vector<u8> rootData;
        };
        struct Copy { gfx::SyncPoint sync{}; u32 page{ 0 }, staging{ 0 }; };
        struct FreeLater { u64 frame{ 0 }; u32 slot{ 0 }; };

        [[nodiscard]] u32 wantedPoolPages();
        void rebuildPool(u32 slots);
        bool recordCopy(u32 page, const u8* data);  // false: no staging room
        void submitCopies();
        void completeCopies(bool wait);
        void publish();
        void setAbsent(u32 page);
        void consumeFeedback(u32 frameSlot);
        void drainIo();
        void issueIo();
        bool makeRoom(u32 forPage);
        void ensureFeedback();

        gfx::GfxDevice& m_device;
        u32 m_vramPool{ kInvalidIndex };  // T15.5
        AsyncFileReader& m_io;
        u32 m_channel{ 0 };
        ClusterStreamingSettings m_settings{};
        ClusterStreamingStats m_stats{};
        std::vector<Mesh> m_meshes;
        std::vector<Page> m_pages;
        std::vector<u32> m_dependencies;  // global page indices
        std::vector<Change> m_changes;
        u64 m_frame{ 0 };
        f64 m_cpuTotalMs{ 0 };
        u64 m_cpuSamples{ 0 };
        u32 m_generation{ 0 };            // reads issued for an older pool are dropped

        gfx::BufferHandle m_pool{};
        u32 m_poolSlots{ 0 }, m_rootTotal{ 0 };
        u32 m_dyingSlots{ 0 };                       // of the pool before, until the frames in flight are done
        u64 m_dyingUntil{ 0 }, m_growAfter{ 0 };
        u32 m_growPause{ kGrowPause };
        static constexpr u32 kGrowPause = 300;       // frames without growing after the memory got short; doubles each time
        bool m_poolStreaming{ true };
        std::vector<u32> m_freeSlots;
        std::deque<FreeLater> m_freeLater;
        u32 m_reserved{ 0 };              // reads that will need a slot
        std::vector<u32> m_wanted;        // scratch: missing pages, most important first
        std::vector<u32> m_victims;       // this frame's replaceable pages, best victim last
        bool m_victimsValid{ false };

        gfx::ComPtr<ID3D12Resource> m_staging;
        u8* m_stagingCpu{ nullptr };
        std::vector<u32> m_freeStaging;
        gfx::CommandList* m_copyList{ nullptr };
        std::vector<Copy> m_recorded;
        std::deque<Copy> m_copies;

        std::vector<u32> m_table;
        u32 m_tableSrv{ kInvalidIndex };
        gfx::BufferHandle m_feedback{};
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_feedbackReadback{};
        std::array<bool, gfx::kMaxFramesInFlight> m_feedbackPending{};
        u32 m_feedbackPages{ 0 };
    };
}
