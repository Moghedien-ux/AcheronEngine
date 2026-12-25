#pragma once

#include <Acheron/Gfx/GfxTypes.h>
#include <Acheron/Gfx/ResourcePool.h>
#include <Acheron/Gfx/ShaderCompiler.h>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace acheron::gfx
{
    class GfxDevice;

    struct BlendState
    {
        bool enable{ false };
        D3D12_BLEND src{ D3D12_BLEND_ONE };
        D3D12_BLEND dst{ D3D12_BLEND_ZERO };
        D3D12_BLEND_OP op{ D3D12_BLEND_OP_ADD };
        D3D12_BLEND srcAlpha{ D3D12_BLEND_ONE };
        D3D12_BLEND dstAlpha{ D3D12_BLEND_ZERO };
        D3D12_BLEND_OP opAlpha{ D3D12_BLEND_OP_ADD };
        u8 writeMask{ D3D12_COLOR_WRITE_ENABLE_ALL };

        static BlendState opaque() { return {}; }
        static BlendState alpha()
        {
            return { true, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD,
                     D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD, D3D12_COLOR_WRITE_ENABLE_ALL };
        }
        static BlendState premultiplied()
        {
            return { true, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD,
                     D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD, D3D12_COLOR_WRITE_ENABLE_ALL };
        }
        static BlendState additive()
        {
            return { true, D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_OP_ADD,
                     D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_OP_ADD, D3D12_COLOR_WRITE_ENABLE_ALL };
        }
    };

    struct GraphicsPipelineDesc
    {
        std::string name{ "GraphicsPipeline" };
        // Either VS(+PS) or [AS+]MS(+PS). Geometry is pulled bindlessly by default
        // (no input layout); `inputLayout` exists for legacy/interop paths.
        ShaderDesc vs, ps, as, ms;
        std::vector<D3D12_INPUT_ELEMENT_DESC> inputLayout;

        D3D12_PRIMITIVE_TOPOLOGY_TYPE topology{ D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE };
        D3D12_FILL_MODE fillMode{ D3D12_FILL_MODE_SOLID };
        D3D12_CULL_MODE cullMode{ D3D12_CULL_MODE_BACK };
        bool frontCounterClockwise{ false };
        i32 depthBias{ 0 };
        f32 depthBiasClamp{ 0.0f };
        f32 slopeScaledDepthBias{ 0.0f };
        bool depthClip{ true };
        bool conservativeRaster{ false };

        bool depthTest{ true };
        bool depthWrite{ true };
        D3D12_COMPARISON_FUNC depthFunc{ D3D12_COMPARISON_FUNC_GREATER_EQUAL };  // reversed-Z
        bool stencilEnable{ false };
        u8 stencilReadMask{ 0xFF };
        u8 stencilWriteMask{ 0xFF };
        D3D12_DEPTH_STENCILOP_DESC stencilFront{ D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS };
        D3D12_DEPTH_STENCILOP_DESC stencilBack{ D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS };

        u32 renderTargetCount{ 0 };
        std::array<DXGI_FORMAT, 8> renderTargetFormats{};
        std::array<BlendState, 8> blend{};
        DXGI_FORMAT depthFormat{ DXGI_FORMAT_UNKNOWN };
        u32 sampleCount{ 1 };
        bool alphaToCoverage{ false };
    };

    struct ComputePipelineDesc
    {
        std::string name{ "ComputePipeline" };
        ShaderDesc cs;
    };

    // ---------------------------------------------------------------------------------
    // PipelineCache — stutter-free PSO management.
    //
    //  * PSOs are built through pipeline state streams (VS/PS and mesh-shader pipelines).
    //  * Every PSO is keyed by a hash of its state + shader bytecode hashes and stored in
    //    an ID3D12PipelineLibrary that is serialized to disk: the second launch loads
    //    driver-compiled PSOs instead of recompiling (no first-use hitches).
    //  * Pipelines can compile asynchronously on the JobSystem; get() returns nullptr until
    //    ready, so the renderer simply skips the draw instead of freezing the frame.
    //  * reloadChangedShaders() rebuilds pipelines whose sources changed on disk (hot reload);
    //    on compile errors the previous PSO keeps running.
    // ---------------------------------------------------------------------------------
    class PipelineCache : NonCopyable
    {
    public:
        // T6.4: every created PSO desc is recorded in `<libraryPath dir>/pso_cache.bin` (hash -> desc).
        // With `warmUp`, the recorded descs are compiled on worker threads at construction, and
        // create*() hands out the pre-built PSO instead of compiling on the calling thread.
        //
        // T18.3: until the first frame is submitted, what is not in that database is compiled on worker threads
        // too: create*() returns at once and get() waits for the one pipeline that is asked for.
        PipelineCache(GfxDevice& device, std::string libraryPath, bool warmUp = true);
        ~PipelineCache();

        [[nodiscard]] PipelineHandle createGraphics(const GraphicsPipelineDesc& desc, bool async = false);
        [[nodiscard]] PipelineHandle createCompute(const ComputePipelineDesc& desc, bool async = false);
        void destroy(PipelineHandle h);

        [[nodiscard]] ID3D12PipelineState* get(PipelineHandle h) const noexcept;
        [[nodiscard]] bool isCompute(PipelineHandle h) const noexcept;
        [[nodiscard]] bool isReady(PipelineHandle h) const noexcept { return get(h) != nullptr; }
        [[nodiscard]] bool hasFailed(PipelineHandle h) const noexcept;

        // The first frame is out: from now on create*() without `async` compiles on the calling thread again.
        void endStartup();
        // For a start-up screen. True while pipelines are being made that the first picture may need; `done` of `total` are ready.
        // T16.6: the database knows which ones were ever asked for. Only these are waited for; the others follow in the background.
        [[nodiscard]] bool startupProgress(u32& done, u32& total) const noexcept;
        // For "is this path possible at all": not failed so far. Never waits, and does not count as use.
        [[nodiscard]] bool canUse(PipelineHandle h) const noexcept;
        // Not compiled yet; never waits, unlike get().
        [[nodiscard]] bool isPending(PipelineHandle h) const noexcept;
        void hurry(PipelineHandle h) noexcept;  // something stands in for it: next in line in the background
        // Writes the pipeline database and the compiled shaders of all its pipelines into `directory`, which a packaged
        // game ships as its ShaderCache. Returns the bytes written; `missing` = shaders the game will have to compile.
        u64 exportTo(const std::string& directory, u32& missing);
        // The list alone, once more: after some frames it is known which pipelines the scene asks for, and a game waits only for these.
        void exportList(const std::string& directory);
        // Blocks until all async compilations finished.
        void waitForPending();
        // Returns how many pipelines were rebuilt.
        u32 reloadChangedShaders();
        // `wait` = false: also while the driver is still busy with pipelines for later.
        void saveLibrary(bool wait = true);
        void stopBackground();  // the program ends: what nobody has begun is left out, and destroy() waits for nothing
        // The same, then a moment. True if the driver is still busy after a moment; it cannot be interrupted.
        [[nodiscard]] bool stillBusyAtEnd();

        [[nodiscard]] u32 pipelineCount() const noexcept { return m_pipelines.aliveCount(); }
        [[nodiscard]] u32 libraryHits() const noexcept { return m_libraryHits.load(); }
        [[nodiscard]] u32 libraryMisses() const noexcept { return m_libraryMisses.load(); }

        // --pso-report: log each PSO compiled on the calling (render) thread after frame 10.
        void setReport(bool on) noexcept { m_report = on; }
        [[nodiscard]] u32 warmHits() const noexcept { return m_warmHits.load(); }
        [[nodiscard]] u32 lateCompiles() const noexcept { return m_lateCompiles.load(); }
        static constexpr u64 kLateFrame = 10;

    private:
        enum class Status : u8 { Pending, Ready, Failed };

        struct Entry
        {
            bool compute{ false };
            GraphicsPipelineDesc graphics;
            ComputePipelineDesc computeDesc;
            ComPtr<ID3D12PipelineState> pso;  // owned
            std::shared_ptr<std::atomic<ID3D12PipelineState*>> live;  // what get() returns
            std::shared_ptr<std::atomic<Status>> status;
            u64 key{ 0 };           // of its description, in the warm-up database
            bool needed{ false };   // startupProgress waits for it
            mutable bool used{ false };  // get() was called
            bool awaited{ false };  // compiled in the background although the caller did not ask for it: get() waits
            std::vector<std::string> dependencies;
        };

        // Compiles shaders + creates (or loads) the PSO. Thread-safe.
        [[nodiscard]] Result<ComPtr<ID3D12PipelineState>> build(const Entry& e, std::vector<std::string>& deps);
        [[nodiscard]] Result<ComPtr<ID3D12PipelineState>> createFromStream(const void* stream, usize size, u64 key, std::string_view name, bool useLibrary = true);
        void finish(PipelineHandle h, Result<ComPtr<ID3D12PipelineState>>&& r, std::vector<std::string>&& deps);
        PipelineHandle enqueue(Entry&& e, bool async);
        void startupWorker();
        void waitFor(PipelineHandle h, const std::atomic<Status>& status) const noexcept;

        GfxDevice& m_device;
        std::string m_libraryPath;
        std::vector<u8> m_libraryBlob;  // must outlive the library
        ComPtr<ID3D12PipelineLibrary1> m_library;
        std::mutex m_libraryMutex;
        bool m_libraryDirty{ false };
        bool m_libraryStale{ false };  // holds entries that no longer match (rebuilt on save)
        std::unordered_map<std::wstring, ComPtr<ID3D12PipelineState>> m_libraryEntries;

        ResourcePool<Entry, PipelineHandle> m_pipelines;
        std::mutex m_entryMutex;
        std::atomic<u32> m_pending{ 0 };
        // T18.3: start-up pipelines
        std::atomic<bool> m_startup{ true };
        // Where the start's time went, summed over all threads; the slowest pipelines of the graphics driver first.
        struct Slow { f64 ms{ 0.0 }; std::string name; };
        std::mutex m_timesMutex;
        f64 m_shaderMs{ 0.0 }, m_driverMs{ 0.0 };
        std::vector<Slow> m_slowest;
        bool m_warmUpEnabled{ true };
        mutable std::mutex m_startupMutex;
        std::condition_variable m_startupWake;
        mutable std::deque<PipelineHandle> m_startupQueue;  // the front is next; get() moves what it waits for there
        std::vector<std::thread> m_startupThreads;
        std::atomic<u32> m_startupCount{ 0 };     // made by the workers
        std::atomic<u32> m_startupCompiles{ 0 };  // of those, not known to the warm-up
        std::atomic<u32> m_libraryHits{ 0 };
        std::atomic<u32> m_libraryMisses{ 0 };

        // Warm-up database (T6.4).
        struct Warm
        {
            ComPtr<ID3D12PipelineState> pso;
            std::vector<std::string> deps;
        };
        // T16.6: whoever needs a known pipeline waits for this one and not for all of them.
        struct WarmItem
        {
            u64 key{ 0 };
            Entry entry;
            Warm made;
            std::vector<PipelineHandle> waiting;  // get it as soon as it is made (m_startupMutex)
            std::atomic<bool> first{ true };  // the program waits for it: some run asked for it, or it costs little
            std::atomic<u32> state{ 0 };  // 0 = nobody began, 1 = being made, 2 = made, 3 = failed, 4 = the program ends
        };
        // `make`: the caller makes it itself if nobody has begun, instead of waiting for its turn.
        [[nodiscard]] bool takeWarm(u64 key, bool make, Warm& out);
        void makeWarm(WarmItem& item);
        void serveWaiting(WarmItem& item);
        void warmUp(bool largestFirst);
        void complete(PipelineHandle h);
        void saveDatabase();
        [[nodiscard]] bool writeDatabase(const std::string& file, const std::unordered_set<u64>& used) const;
        [[nodiscard]] std::unordered_set<u64> usedKeys();  // of this run
        std::string m_dbPath;
        std::mutex m_dbMutex;
        std::unordered_map<u64, std::vector<u8>> m_db;  // desc hash -> serialized desc
        bool m_dbDirty{ false };
        std::unordered_set<u64> m_dbUsed;  // keys some earlier run asked for
        std::unordered_set<u64> m_usedGone;  // of this run, already destroyed (m_entryMutex)
        std::deque<WarmItem> m_warm;                    // neither grows nor moves after the constructor
        std::unordered_map<u64, WarmItem*> m_warmKeys;  // the same
        std::thread m_warmThread;
        std::atomic<u32> m_warmFirst{ 0 };  // how many of them are `first`
        std::atomic<WarmItem*> m_hurry{ nullptr };
        std::atomic<u32> m_firstDone{ 0 }, m_neededPending{ 0 }, m_unknown{ 0 }, m_unknownDone{ 0 };
        std::atomic<bool> m_quit{ false };
        std::atomic<u32> m_building{ 0 };
        std::atomic<u32> m_warmHits{ 0 };
        std::atomic<u32> m_lateCompiles{ 0 };
        bool m_report{ false };
    };
}
