#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Profiler.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
#include <fstream>
#include <thread>
#include <unordered_set>

namespace acheron::gfx
{
    namespace fs = std::filesystem;

    namespace
    {
        // Builds a D3D12 pipeline state stream: a packed sequence of pointer-aligned
        // { type, payload } sub-objects (our replacement for CD3DX12_PIPELINE_STATE_STREAM).
        class StreamBuilder
        {
        public:
            template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, typename T>
            void add(const T& payload)
            {
                struct alignas(void*) Subobject
                {
                    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
                    T payload;
                };
                Subobject s{};
                s.type    = Type;
                s.payload = payload;
                const usize offset = m_data.size();
                m_data.resize(offset + sizeof(Subobject));
                std::memcpy(m_data.data() + offset, &s, sizeof(Subobject));
            }

            [[nodiscard]] const void* data() const noexcept { return m_data.data(); }
            [[nodiscard]] usize size() const noexcept { return m_data.size(); }

        private:
            std::vector<u8> m_data;
        };

        class KeyHasher
        {
        public:
            template <typename T>
            KeyHasher& operator<<(const T& v)
            {
                static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
                m_h = hashCombine(m_h, static_cast<u64>(v));
                return *this;
            }
            KeyHasher& operator<<(std::string_view s)
            {
                m_h = hashCombine(m_h, hashString(s));
                return *this;
            }
            [[nodiscard]] u64 value() const noexcept { return m_h; }

        private:
            u64 m_h{ 0x6a09e667f3bcc909ull };
        };

        D3D12_RENDER_TARGET_BLEND_DESC toD3D(const BlendState& b)
        {
            D3D12_RENDER_TARGET_BLEND_DESC d{};
            d.BlendEnable           = b.enable ? TRUE : FALSE;
            d.LogicOpEnable         = FALSE;
            d.SrcBlend              = b.src;
            d.DestBlend             = b.dst;
            d.BlendOp               = b.op;
            d.SrcBlendAlpha         = b.srcAlpha;
            d.DestBlendAlpha        = b.dstAlpha;
            d.BlendOpAlpha          = b.opAlpha;
            d.LogicOp               = D3D12_LOGIC_OP_NOOP;
            d.RenderTargetWriteMask = b.writeMask;
            return d;
        }

        // pso_cache.bin record (de)serialization. Field by field: no struct padding in the hash.
        struct ByteWriter
        {
            std::vector<u8> b;
            template <typename T> void pod(const T& v)
            {
                static_assert(std::is_trivially_copyable_v<T>);
                const auto* p = reinterpret_cast<const u8*>(&v);
                b.insert(b.end(), p, p + sizeof(T));
            }
            void str(const std::string& s) { pod(static_cast<u32>(s.size())); b.insert(b.end(), s.begin(), s.end()); }
            void shader(const ShaderDesc& d)
            {
                str(d.file); str(d.entry); str(d.profile); str(d.source);
                pod(static_cast<u32>(d.defines.size()));
                for (const auto& x : d.defines) str(x);
            }
        };

        struct ByteReader
        {
            const u8* p;
            const u8* end;
            bool ok{ true };
            template <typename T> T pod()
            {
                T v{};
                if (end - p < static_cast<std::ptrdiff_t>(sizeof(T))) { ok = false; return v; }
                std::memcpy(&v, p, sizeof(T));
                p += sizeof(T);
                return v;
            }
            std::string str()
            {
                const u32 n = pod<u32>();
                if (!ok || static_cast<u32>(end - p) < n) { ok = false; return {}; }
                std::string s(reinterpret_cast<const char*>(p), n);
                p += n;
                return s;
            }
            ShaderDesc shader()
            {
                ShaderDesc d;
                d.file = str(); d.entry = str(); d.profile = str(); d.source = str();
                const u32 n = pod<u32>();
                for (u32 i = 0; ok && i < n; ++i) d.defines.push_back(str());
                return d;
            }
        };

        void writeBlend(ByteWriter& w, const BlendState& s)
        {
            w.pod(s.enable); w.pod(s.src); w.pod(s.dst); w.pod(s.op); w.pod(s.srcAlpha); w.pod(s.dstAlpha); w.pod(s.opAlpha); w.pod(s.writeMask);
        }
        BlendState readBlend(ByteReader& r)
        {
            BlendState s;
            s.enable = r.pod<bool>(); s.src = r.pod<D3D12_BLEND>(); s.dst = r.pod<D3D12_BLEND>(); s.op = r.pod<D3D12_BLEND_OP>();
            s.srcAlpha = r.pod<D3D12_BLEND>(); s.dstAlpha = r.pod<D3D12_BLEND>(); s.opAlpha = r.pod<D3D12_BLEND_OP>(); s.writeMask = r.pod<u8>();
            return s;
        }

        constexpr u64 kDbMagic = 0x3130'4f53'5048'4341ull;  // "ACHPSO01"
        constexpr u64 kDbUsedMagic = 0x3130'4553'5548'4341ull;  // "ACHUSE01", behind the records: the keys that were used
    }

    // Returns empty when the desc cannot be recorded.
    // shortcut: descs with an input layout are not recorded (SemanticName pointers); no live caller uses one.
    static std::vector<u8> serializeDesc(bool compute, const GraphicsPipelineDesc& g, const ComputePipelineDesc& c)
    {
        ByteWriter w;
        w.pod(static_cast<u8>(compute ? 1 : 0));
        if (compute)
        {
            w.str(c.name);
            w.shader(c.cs);
            return std::move(w.b);
        }
        if (!g.inputLayout.empty()) return {};
        w.str(g.name);
        for (const ShaderDesc* s : { &g.vs, &g.ps, &g.as, &g.ms }) w.shader(*s);
        w.pod(g.topology); w.pod(g.fillMode); w.pod(g.cullMode); w.pod(g.frontCounterClockwise); w.pod(g.depthBias);
        w.pod(g.depthBiasClamp); w.pod(g.slopeScaledDepthBias); w.pod(g.depthClip); w.pod(g.conservativeRaster);
        w.pod(g.depthTest); w.pod(g.depthWrite); w.pod(g.depthFunc); w.pod(g.stencilEnable); w.pod(g.stencilReadMask);
        w.pod(g.stencilWriteMask); w.pod(g.stencilFront); w.pod(g.stencilBack); w.pod(g.renderTargetCount);
        w.pod(g.renderTargetFormats);
        for (const BlendState& b : g.blend) writeBlend(w, b);
        w.pod(g.depthFormat); w.pod(g.sampleCount); w.pod(g.alphaToCoverage);
        return std::move(w.b);
    }

    static bool deserializeDesc(const std::vector<u8>& bytes, bool& compute, GraphicsPipelineDesc& g, ComputePipelineDesc& c)
    {
        ByteReader r{ bytes.data(), bytes.data() + bytes.size() };
        compute = r.pod<u8>() != 0;
        if (compute)
        {
            c.name = r.str();
            c.cs   = r.shader();
            return r.ok && r.p == r.end;
        }
        g.name = r.str();
        for (ShaderDesc* s : { &g.vs, &g.ps, &g.as, &g.ms }) *s = r.shader();
        g.topology = r.pod<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(); g.fillMode = r.pod<D3D12_FILL_MODE>(); g.cullMode = r.pod<D3D12_CULL_MODE>();
        g.frontCounterClockwise = r.pod<bool>(); g.depthBias = r.pod<i32>(); g.depthBiasClamp = r.pod<f32>();
        g.slopeScaledDepthBias = r.pod<f32>(); g.depthClip = r.pod<bool>(); g.conservativeRaster = r.pod<bool>();
        g.depthTest = r.pod<bool>(); g.depthWrite = r.pod<bool>(); g.depthFunc = r.pod<D3D12_COMPARISON_FUNC>();
        g.stencilEnable = r.pod<bool>(); g.stencilReadMask = r.pod<u8>(); g.stencilWriteMask = r.pod<u8>();
        g.stencilFront = r.pod<D3D12_DEPTH_STENCILOP_DESC>(); g.stencilBack = r.pod<D3D12_DEPTH_STENCILOP_DESC>();
        g.renderTargetCount = r.pod<u32>(); g.renderTargetFormats = r.pod<std::array<DXGI_FORMAT, 8>>();
        for (BlendState& b : g.blend) b = readBlend(r);
        g.depthFormat = r.pod<DXGI_FORMAT>(); g.sampleCount = r.pod<u32>(); g.alphaToCoverage = r.pod<bool>();
        return r.ok && r.p == r.end;
    }

    static u64 hashBytes(const std::vector<u8>& b)
    {
        return hashString(std::string_view(reinterpret_cast<const char*>(b.data()), b.size()));
    }

    PipelineCache::PipelineCache(GfxDevice& device, std::string libraryPath, bool warmUpEnabled)
        : m_device(device), m_libraryPath(std::move(libraryPath)), m_warmUpEnabled(warmUpEnabled)
    {
        // T6.4: load the desc database and start compiling it before the first frame.
        m_dbPath = (fs::path(m_libraryPath).parent_path() / "pso_cache.bin").string();
        if (std::ifstream f(m_dbPath, std::ios::binary); f)
        {
            u64 magic = 0;
            u32 count = 0;
            f.read(reinterpret_cast<char*>(&magic), 8);
            f.read(reinterpret_cast<char*>(&count), 4);
            for (u32 i = 0; f && magic == kDbMagic && i < count; ++i)
            {
                u32 size = 0;
                f.read(reinterpret_cast<char*>(&size), 4);
                if (!f || size > (1u << 24)) break;
                std::vector<u8> bytes(size);
                f.read(reinterpret_cast<char*>(bytes.data()), size);
                if (f) m_db.emplace(hashBytes(bytes), std::move(bytes));
            }
            magic = count = 0;
            f.read(reinterpret_cast<char*>(&magic), 8);
            f.read(reinterpret_cast<char*>(&count), 4);
            for (u64 key = 0; f && magic == kDbUsedMagic && count > 0; --count)
                if (f.read(reinterpret_cast<char*>(&key), 8)) m_dbUsed.insert(key);
        }
        if (warmUpEnabled)
        {
            for (const auto& [key, bytes] : m_db)
            {
                Entry e{};
                if (!deserializeDesc(bytes, e.compute, e.graphics, e.computeDesc)) continue;
                WarmItem& item = m_warm.emplace_back();
                item.key   = key;
                item.entry = std::move(e);
                item.first = m_dbUsed.empty() || m_dbUsed.contains(key);
                m_warmFirst += item.first;
                m_warmKeys.emplace(key, &item);
            }
        }

        [&] {
        ComPtr<ID3D12Device1> device1;
        if (FAILED(device.native()->QueryInterface(IID_PPV_ARGS(&device1)))) return;

        ComPtr<ID3D12PipelineLibrary> lib;
        {
            std::ifstream f(m_libraryPath, std::ios::binary | std::ios::ate);
            if (f)
            {
                const auto size = static_cast<usize>(f.tellg());
                m_libraryBlob.resize(size);
                f.seekg(0);
                f.read(reinterpret_cast<char*>(m_libraryBlob.data()), static_cast<std::streamsize>(size));
            }
        }
        if (!m_libraryBlob.empty())
        {
            const HRESULT hr = device1->CreatePipelineLibrary(m_libraryBlob.data(), m_libraryBlob.size(), IID_PPV_ARGS(&lib));
            if (FAILED(hr))
            {
                // Driver update / different GPU / corrupt file: start over.
                GFX_LOG_INFO("Pipeline library on disk is stale ({}); rebuilding.", hrToString(hr));
                m_libraryBlob.clear();
                lib.Reset();
            }
        }
        if (!lib && FAILED(device1->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&lib))))
        {
            GFX_LOG_WARN("ID3D12PipelineLibrary unsupported here (e.g. tools attached); PSOs will not be cached on disk.");
            return;
        }
        (void)lib.As(&m_library);
        if (m_library)
        {
            GFX_LOG_INFO("Pipeline library '{}' loaded ({} KiB).", m_libraryPath, m_libraryBlob.size() >> 10);
        }
        }();

        if (!m_warm.empty()) m_warmThread = std::thread([this, first = m_libraryBlob.empty()] { warmUp(first); });
    }

    void PipelineCache::stopBackground()
    {
        m_quit.store(true);
        for (WarmItem& item : m_warm)
            if (u32 none = 0; item.state.compare_exchange_strong(none, 4u))
            {
                item.state.notify_all();
                serveWaiting(item);
            }
    }

    PipelineCache::~PipelineCache()
    {
        stopBackground();
        if (m_warmThread.joinable()) m_warmThread.join();
        waitForPending();
        {
            std::scoped_lock lock(m_startupMutex);
            m_startup.store(false);
        }
        m_startupWake.notify_all();
        for (std::thread& t : m_startupThreads) t.join();
    }

    void PipelineCache::startupWorker()
    {
        while (true)
        {
            PipelineHandle h{};
            {
                std::unique_lock lock(m_startupMutex);
                m_startupWake.wait(lock, [this] { return !m_startupQueue.empty() || !m_startup.load(); });
                if (m_startupQueue.empty()) return;  // the start is over
                h = m_startupQueue.front();
                m_startupQueue.pop_front();
            }
            complete(h);
        }
    }

    void PipelineCache::complete(PipelineHandle h)
    {
        std::vector<std::string> deps;
        Result<ComPtr<ID3D12PipelineState>> r = std::unexpected(std::string("pipeline destroyed"));
        bool needed = false;
        if (Entry* entry = m_pipelines.get(h))
        {
            needed = entry->needed;
            if (Warm w; entry->key != 0 && takeWarm(entry->key, false, w))
            {
                m_warmHits.fetch_add(1);
                r    = std::move(w.pso);
                deps = std::move(w.deps);
            }
            else if (m_quit.load())
            {
                entry->status->store(Status::Failed, std::memory_order_release);
                entry->status->notify_all();
                h = {};
            }
            else
            {
                m_startupCompiles.fetch_add(1);
                r = build(*entry, deps);
                m_unknownDone.fetch_add(1);
            }
        }
        if (h.isValid()) finish(h, std::move(r), std::move(deps));
        if (needed) m_neededPending.fetch_sub(1);
        m_pending.fetch_sub(1);
    }

    void PipelineCache::waitFor(PipelineHandle h, const std::atomic<Status>& status) const noexcept
    {
        ACH_PROFILE_SCOPE("PSO wait");
        const auto t0 = std::chrono::steady_clock::now();
        // T16.6: nobody has begun it? Then this thread makes it: the workers may all be busy with large ones.
        auto& self = const_cast<PipelineCache&>(*this);
        bool mine = false;
        {
            std::scoped_lock lock(m_startupMutex);
            const auto it = std::find(m_startupQueue.begin(), m_startupQueue.end(), h);
            mine = it != m_startupQueue.end();
            if (mine) m_startupQueue.erase(it);
        }
        if (mine) self.complete(h);
        else if (const Entry* e = m_pipelines.get(h); e && e->key != 0)
            if (const auto it = m_warmKeys.find(e->key); it != m_warmKeys.end())
                if (u32 none = 0; it->second->state.compare_exchange_strong(none, 1u)) self.makeWarm(*it->second);
        status.wait(Status::Pending, std::memory_order_acquire);
        if (const Entry* e = m_pipelines.get(h); m_report && e)
        {
            GFX_LOG_INFO("PSO report: waited {:.0f} ms for '{}' at start-up.", std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                e->compute ? e->computeDesc.name : e->graphics.name);
        }
    }

    void PipelineCache::endStartup()
    {
        {
            std::scoped_lock lock(m_startupMutex);
            if (!m_startup.exchange(false)) return;
        }
        m_startupWake.notify_all();
        std::string slowest;
        std::scoped_lock lock(m_timesMutex);
        if (m_report)  // --pso-report: all of them, a line each
            for (const Slow& s : m_slowest) GFX_LOG_INFO("PSO report: {:.0f} ms of the graphics driver for '{}'.", s.ms, s.name);
        if (m_slowest.size() > 6) m_slowest.resize(6);
        for (const Slow& s : m_slowest) slowest += std::format("{}{} {:.0f} ms", slowest.empty() ? "" : ", ", s.name, s.ms);
        GFX_LOG_INFO("Start-up: {} pipelines, {} of them new. On all threads: shaders {:.0f} ms, graphics driver {:.0f} ms (slowest: {}).",
            m_startupCount.load(), m_startupCompiles.load(), m_shaderMs, m_driverMs, slowest);
    }

    void PipelineCache::makeWarm(WarmItem& item)
    {
        auto r = build(item.entry, item.made.deps);
        if (r) item.made.pso = std::move(*r);
        item.state.store(r ? 2u : 3u, std::memory_order_release);
        item.state.notify_all();
        if (item.first) m_firstDone.fetch_add(1);
        serveWaiting(item);
    }

    void PipelineCache::serveWaiting(WarmItem& item)
    {
        std::vector<PipelineHandle> waiting;
        {
            std::scoped_lock lock(m_startupMutex);
            waiting.swap(item.waiting);
        }
        for (const PipelineHandle h : waiting) complete(h);
    }

    void PipelineCache::warmUp(bool largestFirst)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const u32 cores = (std::max)(std::thread::hardware_concurrency(), 4u);
        const u32 count = static_cast<u32>(m_warm.size()), most = std::clamp<u32>(cores - 2, 1u, count);
        const auto onAll = [&](u32 from, u32 to, u32 workers, bool quietly, auto&& each) {
            std::atomic<u32> next{ from };
            const auto work = [&] {
                if (quietly) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
                for (u32 i = next.fetch_add(1); i < to && !m_quit.load(); i = next.fetch_add(1)) each(i);
            };
            std::vector<std::jthread> pool;
            for (u32 i = 1; i < workers; ++i) pool.emplace_back(work);
            work();
        };
        std::vector<std::pair<u64, u32>> order(count);
        for (u32 i = 0; i < count; ++i) order[i] = { 0, i };
        // T16.6: the driver has seen none of these and needs seconds for the large ones. They come first, or the last of them runs alone.
        if (largestFirst)
        {
            onAll(0, count, most, false, [&](u32 i) {
                const Entry& e = m_warm[i].entry;
                for (const ShaderDesc* d : { &e.computeDesc.cs, &e.graphics.vs, &e.graphics.ps, &e.graphics.as, &e.graphics.ms })
                    if (d->isValid())
                        if (const auto s = m_device.shaders().compile(*d); s && *s) order[i].first += (*s)->bytecode.size();
            });
            std::ranges::sort(order, std::greater<>{});
            // The driver needs about 20 ms for each KiB of a large shader, but next to nothing for the many small ones. Those are made in any
            // case: an effect that shows up for the first time in the middle of a fight must not stop the picture.
            for (const auto& [bytes, i] : order)
                if (bytes < 100u * 1024u && !m_warm[i].first.exchange(true)) m_warmFirst.fetch_add(1);
            if (m_report) for (const auto& [bytes, i] : order) GFX_LOG_INFO("PSO report: {} KiB of shader in '{}'.", bytes / 1024, m_warm[i].entry.compute ? m_warm[i].entry.computeDesc.name : m_warm[i].entry.graphics.name);
        }
        std::ranges::stable_partition(order, [&](const auto& o) { return m_warm[o.second].first.load(); });
        const auto make = [&](u32 i) {
            if (WarmItem* wanted = m_hurry.exchange(nullptr))
                if (u32 none = 0; wanted->state.compare_exchange_strong(none, 1u)) makeWarm(*wanted);
            WarmItem& item = m_warm[order[i].second];
            if (u32 none = 0; item.state.compare_exchange_strong(none, 1u)) makeWarm(item);
        };
        onAll(0, m_warmFirst, most, false, make);
        const auto ms = [&] { return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
        if (m_warmFirst > 0) GFX_LOG_INFO("PSO warm-up: {} pipelines from '{}' in {:.1f} ms on {} worker threads.", m_warmFirst.load(), m_dbPath, ms(), most);
        // Those nobody has asked for so far, while the program already runs.
        onAll(m_warmFirst, count, (std::max)(cores / 4u, 1u), true, make);
        u32 failed = 0;
        for (WarmItem& item : m_warm)
        {
            item.state.wait(1u);  // begun by a thread that could not wait
            if (item.state.load() != 3u) continue;
            ++failed;  // shader gone or broken: drop the record so it is not retried every launch
            std::scoped_lock lock(m_dbMutex);
            m_db.erase(item.key);
            m_dbDirty = true;
        }
        if (failed) GFX_LOG_INFO("PSO warm-up: {} pipelines failed and were dropped.", failed);
        if (!m_quit.load() && count > m_warmFirst) GFX_LOG_INFO("PSO warm-up: {} more, not needed so far, by {:.1f} s after the start.", count - m_warmFirst, ms() / 1000.0);
    }

    bool PipelineCache::takeWarm(u64 key, bool make, Warm& out)
    {
        const auto it = m_warmKeys.find(key);
        if (it == m_warmKeys.end()) return false;
        WarmItem& item = *it->second;
        if (u32 none = 0; make && item.state.compare_exchange_strong(none, 1u)) makeWarm(item);
        for (u32 state = item.state.load(std::memory_order_acquire); state < 2u; state = item.state.load(std::memory_order_acquire)) item.state.wait(state, std::memory_order_acquire);
        if (item.state.load(std::memory_order_acquire) != 2u) return false;
        out = item.made;
        return true;
    }

    void PipelineCache::saveDatabase()
    {
        const std::unordered_set<u64> now = usedKeys();
        std::scoped_lock lock(m_dbMutex);
        for (const u64 key : now) if (m_dbUsed.insert(key).second) m_dbDirty = true;
        if (!m_dbDirty) return;
        std::error_code ec;
        const fs::path path(m_dbPath);
        if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
        const fs::path tmp = path.string() + ".tmp";
        if (!writeDatabase(tmp.string(), m_dbUsed)) return;
        fs::rename(tmp, path, ec);
        if (!ec) m_dbDirty = false;
        GFX_LOG_INFO("PSO database '{}' saved ({} pipelines).", m_dbPath, m_db.size());
    }

    bool PipelineCache::writeDatabase(const std::string& file, const std::unordered_set<u64>& used) const
    {
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        const u32 count = static_cast<u32>(m_db.size());
        f.write(reinterpret_cast<const char*>(&kDbMagic), 8);
        f.write(reinterpret_cast<const char*>(&count), 4);
        for (const auto& [key, bytes] : m_db)
        {
            const u32 size = static_cast<u32>(bytes.size());
            f.write(reinterpret_cast<const char*>(&size), 4);
            f.write(reinterpret_cast<const char*>(bytes.data()), size);
        }
        const u32 usedCount = static_cast<u32>(used.size());
        f.write(reinterpret_cast<const char*>(&kDbUsedMagic), 8);
        f.write(reinterpret_cast<const char*>(&usedCount), 4);
        for (const u64 key : used) f.write(reinterpret_cast<const char*>(&key), 8);
        return static_cast<bool>(f);
    }

    void PipelineCache::exportList(const std::string& directory)
    {
        const std::unordered_set<u64> used = usedKeys();
        std::scoped_lock lock(m_dbMutex);
        if (writeDatabase((fs::path(directory) / "pso_cache.bin").string(), used)) GFX_LOG_INFO("A game made here waits for {} of {} pipelines at its first start.", used.size(), m_db.size());
    }

    u64 PipelineCache::exportTo(const std::string& directory, u32& missing)
    {
        waitForPending();
        missing = 0;
        std::error_code ec;
        const fs::path out(directory);
        fs::create_directories(out, ec);
        std::unordered_set<u64> used = usedKeys();
        std::scoped_lock lock(m_dbMutex);
        if (m_device.framesShown() < 30) used.insert(m_dbUsed.begin(), m_dbUsed.end());  // too early to know: those of earlier runs, too
        if (!writeDatabase((out / "pso_cache.bin").string(), used)) return 0;
        std::unordered_set<u64> done;
        const auto shader = [&](const ShaderDesc& d) {
            if (d.isValid() && done.insert(d.hash()).second && !m_device.shaders().exportCompiled(d, out)) ++missing;
        };
        for (const auto& [key, bytes] : m_db)
        {
            Entry e{};
            if (!deserializeDesc(bytes, e.compute, e.graphics, e.computeDesc)) continue;
            if (e.compute) { shader(e.computeDesc.cs); continue; }
            for (const ShaderDesc* d : { &e.graphics.vs, &e.graphics.ps, &e.graphics.as, &e.graphics.ms }) shader(*d);
        }
        u64 total = 0;
        for (const auto& f : fs::directory_iterator(out, ec)) total += f.file_size(ec);
        return total;
    }

    bool PipelineCache::startupProgress(u32& done, u32& total) const noexcept
    {
        total = m_warmFirst + m_unknown.load();
        done  = (std::min)(m_firstDone.load() + m_unknownDone.load(), total);
        return m_neededPending.load() > 0 || (m_firstDone.load() < m_warmFirst && !m_quit.load());  // some are created only when the first frame wants them
    }

    void PipelineCache::hurry(PipelineHandle h) noexcept
    {
        const Entry* e = m_pipelines.get(h);
        if (const auto known = e ? m_warmKeys.find(e->key) : m_warmKeys.end(); known != m_warmKeys.end()) m_hurry.store(known->second);
    }

    bool PipelineCache::isPending(PipelineHandle h) const noexcept
    {
        const Entry* e = m_pipelines.get(h);
        return e && e->status->load(std::memory_order_acquire) == Status::Pending;
    }

    PipelineHandle PipelineCache::createGraphics(const GraphicsPipelineDesc& desc, bool async)
    {
        Entry e{};
        e.compute  = false;
        e.graphics = desc;
        return enqueue(std::move(e), async);
    }

    PipelineHandle PipelineCache::createCompute(const ComputePipelineDesc& desc, bool async)
    {
        Entry e{};
        e.compute     = true;
        e.computeDesc = desc;
        return enqueue(std::move(e), async);
    }

    PipelineHandle PipelineCache::enqueue(Entry&& e, bool async)
    {
        e.live   = std::make_shared<std::atomic<ID3D12PipelineState*>>(nullptr);
        e.status = std::make_shared<std::atomic<Status>>(Status::Pending);

        std::vector<u8> bytes = serializeDesc(e.compute, e.graphics, e.computeDesc);
        const u64 key = bytes.empty() ? 0 : hashBytes(bytes);
        if (key != 0)
        {
            std::scoped_lock lock(m_dbMutex);
            if (m_db.try_emplace(key, std::move(bytes)).second) m_dbDirty = true;
        }
        const std::string name = e.compute ? e.computeDesc.name : e.graphics.name;
        e.awaited = !async;
        e.key     = key;
        const PipelineHandle h = m_pipelines.create(std::move(e));

        const bool startup = m_warmUpEnabled && m_startup.load();
        if (Warm w; !startup && key != 0 && takeWarm(key, true, w))
        {
            m_warmHits.fetch_add(1);
            finish(h, std::move(w.pso), std::move(w.deps));
            return h;
        }

        if (startup)
        {
            m_startupCount.fetch_add(1);
            m_pending.fetch_add(1);
            {
                const auto known = m_warmKeys.find(key);
                Entry& mine = *m_pipelines.get(h);
                mine.needed = key == 0 || known == m_warmKeys.end() || known->second->first;
                if (mine.needed) m_neededPending.fetch_add(1);
                if (key == 0 || known == m_warmKeys.end()) m_unknown.fetch_add(1);
            }
            // Known: whoever makes it hands it out. No thread waits for that.
            if (const auto known = m_warmKeys.find(key); key != 0 && known != m_warmKeys.end())
            {
                {
                    std::scoped_lock lock(m_startupMutex);
                    if (known->second->state.load(std::memory_order_acquire) < 2u)
                    {
                        known->second->waiting.push_back(h);
                        return h;
                    }
                }
                complete(h);
                return h;
            }
            std::scoped_lock lock(m_startupMutex);
            m_startupQueue.push_back(h);
            const u32 most = (std::max)(std::thread::hardware_concurrency(), 4u) - 2;
            if (m_startupThreads.size() < most) m_startupThreads.emplace_back([this] { startupWorker(); });
            m_startupWake.notify_one();
            return h;
        }

        JobSystem* jobs = m_device.jobSystem();
        if (async && jobs)
        {
            m_pending.fetch_add(1);
            (void)jobs->enqueue([this, h] {
                std::vector<std::string> deps;
                Result<ComPtr<ID3D12PipelineState>> r = std::unexpected(std::string("pipeline destroyed"));
                if (Entry* entry = m_pipelines.get(h)) r = build(*entry, deps);
                finish(h, std::move(r), std::move(deps));
                m_pending.fetch_sub(1);
            });
        }
        else
        {
            const auto t0 = std::chrono::steady_clock::now();
            std::vector<std::string> deps;
            auto r = build(*m_pipelines.get(h), deps);
            finish(h, std::move(r), std::move(deps));
            if (const u64 frame = m_device.framesShown(); frame > kLateFrame)
            {
                m_lateCompiles.fetch_add(1);
                if (m_report)
                {
                    GFX_LOG_WARN("PSO report: '{}' compiled on the render thread at frame {} ({:.2f} ms).", name, frame,
                        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count());
                }
            }
        }
        return h;
    }

    Result<ComPtr<ID3D12PipelineState>> PipelineCache::build(const Entry& e, std::vector<std::string>& deps)
    {
        struct Busy { std::atomic<u32>& n; explicit Busy(std::atomic<u32>& c) : n(c) { n.fetch_add(1); } ~Busy() { n.fetch_sub(1); } } busy(m_building);
        ACH_PROFILE_SCOPE("PSO create");  // T17.5: DXC + CreatePipelineState — a CPU hitch; runs on warm-up/job/render threads
        ShaderCompiler& sc = m_device.shaders();
        auto compileOne = [&](const ShaderDesc& d) -> Result<std::shared_ptr<const CompiledShader>> {
            if (!d.isValid()) return std::shared_ptr<const CompiledShader>{};
            const auto t0 = std::chrono::steady_clock::now();
            auto r = sc.compile(d);
            if (m_startup.load())
            {
                std::scoped_lock lock(m_timesMutex);
                m_shaderMs += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
            }
            if (r && *r) deps.insert(deps.end(), (*r)->dependencies.begin(), (*r)->dependencies.end());
            return r;
        };

        StreamBuilder stream;
        KeyHasher key;
        stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE>(m_device.rootSignature());

        if (e.compute)
        {
            auto cs = compileOne(e.computeDesc.cs);
            if (!cs) return std::unexpected(cs.error());
            if (!*cs) return std::unexpected(std::format("Compute pipeline '{}' has no shader", e.computeDesc.name));
            stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS>((*cs)->view());
            key << std::string_view("CS") << (*cs)->bytecodeHash;
            return createFromStream(stream.data(), stream.size(), key.value(), e.computeDesc.name);
        }

        const GraphicsPipelineDesc& g = e.graphics;
        auto vs = compileOne(g.vs);
        auto ps = compileOne(g.ps);
        auto as = compileOne(g.as);
        auto ms = compileOne(g.ms);
        for (auto* r : { &vs, &ps, &as, &ms })
        {
            if (!*r) return std::unexpected(r->error());
        }
        const bool meshPipeline = static_cast<bool>(*ms);
        if (!meshPipeline && !*vs) return std::unexpected(std::format("Pipeline '{}' needs a VS or MS", g.name));

        key << std::string_view("GFX");
        if (*vs) { stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS>((*vs)->view()); key << (*vs)->bytecodeHash; }
        if (*as) { stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS>((*as)->view()); key << (*as)->bytecodeHash; }
        if (*ms) { stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS>((*ms)->view()); key << (*ms)->bytecodeHash; }
        if (*ps) { stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS>((*ps)->view()); key << (*ps)->bytecodeHash; }

        D3D12_BLEND_DESC blend{};
        blend.AlphaToCoverageEnable  = g.alphaToCoverage ? TRUE : FALSE;
        blend.IndependentBlendEnable = TRUE;
        for (u32 i = 0; i < 8; ++i)
        {
            blend.RenderTarget[i] = toD3D(g.blend[i]);
            const BlendState& b = g.blend[i];
            key << b.enable << b.src << b.dst << b.op << b.srcAlpha << b.dstAlpha << b.opAlpha << b.writeMask;
        }
        stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND>(blend);
        stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK>(UINT_MAX);

        D3D12_RASTERIZER_DESC rs{};
        rs.FillMode              = g.fillMode;
        rs.CullMode              = g.cullMode;
        rs.FrontCounterClockwise = g.frontCounterClockwise ? TRUE : FALSE;
        rs.DepthBias             = g.depthBias;
        rs.DepthBiasClamp        = g.depthBiasClamp;
        rs.SlopeScaledDepthBias  = g.slopeScaledDepthBias;
        rs.DepthClipEnable       = g.depthClip ? TRUE : FALSE;
        rs.ConservativeRaster    = g.conservativeRaster ? D3D12_CONSERVATIVE_RASTERIZATION_MODE_ON : D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
        stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER>(rs);
        std::array<u32, 3> biasBits{};
        std::memcpy(&biasBits[0], &g.depthBiasClamp, 4);
        std::memcpy(&biasBits[1], &g.slopeScaledDepthBias, 4);
        key << g.fillMode << g.cullMode << g.frontCounterClockwise << g.depthBias << biasBits[0] << biasBits[1]
            << g.depthClip << g.conservativeRaster;

        D3D12_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable      = g.depthTest ? TRUE : FALSE;
        ds.DepthWriteMask   = g.depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        ds.DepthFunc        = g.depthFunc;
        ds.StencilEnable    = g.stencilEnable ? TRUE : FALSE;
        ds.StencilReadMask  = g.stencilReadMask;
        ds.StencilWriteMask = g.stencilWriteMask;
        ds.FrontFace        = g.stencilFront;
        ds.BackFace         = g.stencilBack;
        stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL>(ds);
        key << g.depthTest << g.depthWrite << g.depthFunc << g.stencilEnable << g.stencilReadMask << g.stencilWriteMask;
        for (const auto* s : { &g.stencilFront, &g.stencilBack })
        {
            key << s->StencilFailOp << s->StencilDepthFailOp << s->StencilPassOp << s->StencilFunc;
        }

        if (!g.inputLayout.empty())
        {
            D3D12_INPUT_LAYOUT_DESC il{ g.inputLayout.data(), static_cast<UINT>(g.inputLayout.size()) };
            stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT>(il);
            for (const auto& el : g.inputLayout)
            {
                key << std::string_view(el.SemanticName ? el.SemanticName : "") << el.SemanticIndex << el.Format
                    << el.InputSlot << el.AlignedByteOffset << el.InputSlotClass << el.InstanceDataStepRate;
            }
        }
        if (!meshPipeline)
        {
            stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY>(g.topology);
            key << g.topology;
        }

        D3D12_RT_FORMAT_ARRAY rts{};
        rts.NumRenderTargets = g.renderTargetCount;
        for (u32 i = 0; i < g.renderTargetCount && i < 8; ++i)
        {
            rts.RTFormats[i] = g.renderTargetFormats[i];
            key << g.renderTargetFormats[i];
        }
        stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS>(rts);
        stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT>(g.depthFormat);

        DXGI_SAMPLE_DESC sample{ g.sampleCount, 0 };
        stream.add<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC>(sample);
        key << g.renderTargetCount << g.depthFormat << g.sampleCount << g.alphaToCoverage;

        // Mesh-shader pipelines do not round-trip through ID3D12PipelineLibrary on every driver
        // (LoadPipeline reports a desc mismatch), so they rely on the DXC disk cache only.
        return createFromStream(stream.data(), stream.size(), key.value(), g.name, !meshPipeline);
    }

    Result<ComPtr<ID3D12PipelineState>> PipelineCache::createFromStream(const void* data, usize size, u64 key, std::string_view name, bool useLibrary)
    {
        D3D12_PIPELINE_STATE_STREAM_DESC sd{};
        sd.pPipelineStateSubobjectStream = const_cast<void*>(data);
        sd.SizeInBytes                   = size;

        const std::wstring libName = std::format(L"{:016x}", key);
        ComPtr<ID3D12PipelineState> pso;

        if (m_library && useLibrary)
        {
            std::scoped_lock lock(m_libraryMutex);
            if (SUCCEEDED(m_library->LoadPipeline(libName.c_str(), &sd, IID_PPV_ARGS(&pso))))
            {
                m_libraryHits.fetch_add(1);
                setDebugName(pso.Get(), name);
                m_libraryEntries[libName] = pso;
                return pso;
            }
        }

        const auto t0 = std::chrono::steady_clock::now();
        const HRESULT hr = m_device.native2()->CreatePipelineState(&sd, IID_PPV_ARGS(&pso));
        if (m_startup.load())
        {
            const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::scoped_lock lock(m_timesMutex);
            m_driverMs += ms;
            m_slowest.insert(std::upper_bound(m_slowest.begin(), m_slowest.end(), ms, [](f64 a, const Slow& b) { return a > b.ms; }), { ms, std::string(name) });
            if (!m_report && m_slowest.size() > 6) m_slowest.pop_back();
        }
        if (FAILED(hr))
        {
            return std::unexpected(std::format("CreatePipelineState('{}') failed: {}", name, hrToString(hr)));
        }
        setDebugName(pso.Get(), name);
        m_libraryMisses.fetch_add(1);

        if (m_library && useLibrary)
        {
            std::scoped_lock lock(m_libraryMutex);
            const bool known = m_libraryEntries.contains(libName);
            m_libraryEntries[libName] = pso;
            const HRESULT st = m_library->StorePipeline(libName.c_str(), pso.Get());
            if (SUCCEEDED(st)) m_libraryDirty = true;
            else if (!known)
            {
                // The name exists but its stored PSO did not match (stale cache from another
                // build/driver): rebuild the library from this run's pipelines when saving.
                m_libraryStale = true;
                m_libraryDirty = true;
                GFX_LOG_INFO("Pipeline library entry for '{}' was stale; it will be replaced.", name);
            }
            else
            {
                GFX_LOG_WARN("Pipelines share library key {:016x} (latest: '{}'); keys must be unique.", key, name);
            }
        }
        return pso;
    }

    void PipelineCache::finish(PipelineHandle h, Result<ComPtr<ID3D12PipelineState>>&& r, std::vector<std::string>&& deps)
    {
        std::scoped_lock lock(m_entryMutex);
        Entry* e = m_pipelines.get(h);
        if (!e) return;
        const std::string& name = e->compute ? e->computeDesc.name : e->graphics.name;
        const auto status = e->status;  // the entry may be gone right after this
        if (r)
        {
            e->pso = std::move(*r);
            e->live->store(e->pso.Get(), std::memory_order_release);
            e->dependencies = std::move(deps);
            e->status->store(Status::Ready, std::memory_order_release);
        }
        else
        {
            GFX_LOG_ERROR("Pipeline '{}' failed to build:\n{}", name, r.error());
            e->dependencies = std::move(deps);
            e->status->store(Status::Failed, std::memory_order_release);
        }
        status->notify_all();
    }

    void PipelineCache::destroy(PipelineHandle h)
    {
        if (const Entry* e = m_pipelines.get(h); e && e->status->load(std::memory_order_acquire) == Status::Pending)
        {
            if (m_quit.load()) return;  // T16.6: goes with the device
            waitFor(h, *e->status);
        }
        std::scoped_lock lock(m_entryMutex);
        if (auto e = m_pipelines.release(h))
        {
            if (e->used && e->key != 0) m_usedGone.insert(e->key);
            if (e->pso) m_device.deferRelease(ComPtr<IUnknown>(e->pso));
        }
    }

    ID3D12PipelineState* PipelineCache::get(PipelineHandle h) const noexcept
    {
        const Entry* e = m_pipelines.get(h);
        if (!e) return nullptr;
        if (!e->used)
        {
            std::atomic_ref(e->used).store(true, std::memory_order_relaxed);
            if (m_report) GFX_LOG_INFO("PSO report: '{}' is used.", e->compute ? e->computeDesc.name : e->graphics.name);
        }
        if (e->awaited && e->status->load(std::memory_order_acquire) == Status::Pending) waitFor(h, *e->status);
        return e->live->load(std::memory_order_acquire);
    }

    bool PipelineCache::canUse(PipelineHandle h) const noexcept
    {
        const Entry* e = m_pipelines.get(h);
        return e && e->status->load(std::memory_order_acquire) != Status::Failed;
    }

    std::unordered_set<u64> PipelineCache::usedKeys()
    {
        std::scoped_lock lock(m_entryMutex);
        std::unordered_set<u64> keys = m_usedGone;
        m_pipelines.forEach([&](PipelineHandle, const Entry& e) { if (e.used && e.key != 0) keys.insert(e.key); });
        return keys;
    }

    bool PipelineCache::isCompute(PipelineHandle h) const noexcept
    {
        const Entry* e = m_pipelines.get(h);
        return e && e->compute;
    }

    bool PipelineCache::hasFailed(PipelineHandle h) const noexcept
    {
        const Entry* e = m_pipelines.get(h);
        if (e && e->awaited && e->status->load(std::memory_order_acquire) == Status::Pending) waitFor(h, *e->status);
        return !e || e->status->load(std::memory_order_acquire) == Status::Failed;
    }

    void PipelineCache::waitForPending()
    {
        while (m_pending.load() > 0) std::this_thread::yield();
    }

    u32 PipelineCache::reloadChangedShaders()
    {
        const std::vector<std::string> changed = m_device.shaders().pollChangedFiles();
        if (changed.empty()) return 0;
        waitForPending();

        const std::unordered_set<std::string> changedSet(changed.begin(), changed.end());
        for (const auto& c : changed) GFX_LOG_INFO("Shader source changed: {}", c);

        std::vector<PipelineHandle> affected;
        m_pipelines.forEach([&](PipelineHandle h, Entry& e) {
            for (const auto& dep : e.dependencies)
            {
                if (changedSet.contains(dep)) { affected.push_back(h); break; }
            }
        });

        u32 rebuilt = 0;
        for (PipelineHandle h : affected)
        {
            Entry* e = m_pipelines.get(h);
            if (!e) continue;
            std::vector<std::string> deps;
            auto r = build(*e, deps);
            const std::string& name = e->compute ? e->computeDesc.name : e->graphics.name;
            if (!r)
            {
                GFX_LOG_ERROR("Hot reload of '{}' failed — keeping previous pipeline:\n{}", name, r.error());
                continue;
            }
            std::scoped_lock lock(m_entryMutex);
            if (e->pso) m_device.deferRelease(ComPtr<IUnknown>(e->pso));  // GPU may still be using it
            e->pso = std::move(*r);
            e->live->store(e->pso.Get(), std::memory_order_release);
            e->status->store(Status::Ready, std::memory_order_release);
            e->dependencies = std::move(deps);
            ++rebuilt;
            GFX_LOG_INFO("Hot-reloaded pipeline '{}'.", name);
        }
        return rebuilt;
    }

    bool PipelineCache::stillBusyAtEnd()
    {
        stopBackground();
        for (u32 i = 0; i < 30 && m_building.load() > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return m_building.load() > 0;
    }

    void PipelineCache::saveLibrary(bool wait)
    {
        stopBackground();
        if (wait) waitForPending();
        if (wait && m_warmThread.joinable()) m_warmThread.join();
        saveDatabase();
        GFX_LOG_INFO("PSO report: {} pipelines compiled on the render thread after frame {} ({} served by warm-up).",
            m_lateCompiles.load(), kLateFrame, m_warmHits.load());
        std::scoped_lock lock(m_libraryMutex);
        const bool oversized = m_warmUpEnabled && m_libraryBlob.size() > (128u << 20);  // grown before T18.3
        if (!m_library || (!m_libraryDirty && !oversized)) return;

        // T18.3: new pipelines mean changed shaders, and a library never forgets the old ones (it had grown to 600 MB). The warm-up
        // has loaded everything the database knows, so a library made of this run's pipelines is complete.
        if (m_libraryStale || m_warmUpEnabled)
        {
            ComPtr<ID3D12Device1> device1;
            ComPtr<ID3D12PipelineLibrary> fresh;
            if (SUCCEEDED(m_device.native()->QueryInterface(IID_PPV_ARGS(&device1))) &&
                SUCCEEDED(device1->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&fresh))))
            {
                ComPtr<ID3D12PipelineLibrary1> fresh1;
                (void)fresh.As(&fresh1);
                if (fresh1)
                {
                    for (const auto& [n, p] : m_libraryEntries) (void)fresh1->StorePipeline(n.c_str(), p.Get());
                    m_library = fresh1;
                    GFX_LOG_INFO("Pipeline library rebuilt ({} pipelines; stale entries dropped).", m_libraryEntries.size());
                }
            }
            m_libraryStale = false;
        }

        const SIZE_T size = m_library->GetSerializedSize();
        std::vector<u8> blob(size);
        if (FAILED(m_library->Serialize(blob.data(), size)))
        {
            GFX_LOG_WARN("Pipeline library serialization failed.");
            return;
        }

        std::error_code ec;
        const fs::path path(m_libraryPath);
        if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
        const fs::path tmp = path.string() + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return;
            f.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
        }
        fs::rename(tmp, path, ec);
        if (!ec)
        {
            m_libraryDirty = false;
            GFX_LOG_INFO("Pipeline library saved ({} KiB, {} hits / {} new this run).", size >> 10, m_libraryHits.load(), m_libraryMisses.load());
        }
    }
}
