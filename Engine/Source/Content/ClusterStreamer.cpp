#include <Acheron/Content/ClusterStreamer.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Gfx/CommandList.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>

namespace acheron::content
{
    using namespace gfx;

    ClusterStreamer::ClusterStreamer(GfxDevice& device, AsyncFileReader& io)
        : m_device(device), m_io(io), m_channel(io.openChannel())
    {
        m_vramPool = device.vram().addPool("Cluster pages", 3);
    }

    ClusterStreamer::~ClusterStreamer()
    {
        submitCopies();
        if (m_staging)
        {
            m_device.copyQueue().waitIdle();
            m_staging->Unmap(0, nullptr);
            m_device.deferRelease(ComPtr<IUnknown>(m_staging));
        }
        if (m_pool.isValid()) m_device.destroy(m_pool);
        if (m_feedback.isValid()) m_device.destroy(m_feedback);
        for (auto& rb : m_feedbackReadback)
            if (rb.isValid()) m_device.destroy(rb);
    }

    u32 ClusterStreamer::add(u64 meshKey, const ClusterPageSet& set, const std::filesystem::path& file, u64 pagesOffset)
    {
        const u32 first = static_cast<u32>(m_pages.size()), count = static_cast<u32>(set.pages.size());
        if (count == 0 || first + count > kClusterMaxPages)
        {
            ACH_LOG_WARN("Clusters", "Page limit ({}) reached; '{}' not streamed.", kClusterMaxPages, file.string());
            return kInvalidIndex;
        }
        Mesh m{};
        m.key       = meshKey;
        m.file      = file;
        m.offset    = pagesOffset;
        m.firstPage = first;
        m.pageCount = count;
        m.rootPages = set.rootPages;
        m.rootData.resize(static_cast<usize>(set.rootPages) * kClusterPageBytes);
        if (!readStored(file, pagesOffset, m.rootData.size(), m.rootData.data()))
        {
            ACH_LOG_WARN("Clusters", "Could not read the root pages of '{}'.", file.string());
            return kInvalidIndex;
        }
        const u32 depBase = static_cast<u32>(m_dependencies.size());
        for (u32 d : set.dependencies) m_dependencies.push_back(first + d);
        for (u32 p = 0; p < count; ++p)
        {
            Page page{};
            page.sphere          = set.pages[p].sphere;
            page.maxError        = set.pages[p].maxError;
            page.mesh            = static_cast<u32>(m_meshes.size());
            page.firstDependency = depBase + set.pages[p].firstDependency;
            page.dependencyCount = set.pages[p].dependencyCount;
            page.root            = p < set.rootPages;
            m_pages.push_back(page);
        }
        m_rootTotal += set.rootPages;
        m_meshes.push_back(std::move(m));
        return first;
    }

    u32 ClusterStreamer::wantedPoolPages()
    {
        const u32 total = static_cast<u32>(m_pages.size());
        constexpr u32 kMaxSlots = (2048u << 20) / kClusterPageBytes;
        if (!m_settings.streaming) return (std::min)(total, kMaxSlots);
        // The roots always fit, with some room to stream in.
        const u32 least  = (std::min)(m_rootTotal + 32u, kMaxSlots);
        const u32 budget = std::clamp(m_settings.budgetMB * (1048576u / kClusterPageBytes), least, kMaxSlots);
        const u32 slots  = (std::min)(total, budget);
        // T15.5: the share of the video memory. A new size drops every page, so it moves in steps of 32 MiB.
        constexpr u32 kStep = (32u << 20) / kClusterPageBytes;
        const u64 bytes = kClusterPageBytes;
        m_device.vram().report(m_vramPool, m_pool.isValid() ? (m_poolSlots + (m_frame < m_dyingUntil ? m_dyingSlots : 0)) * bytes : 0, (std::min)(least, slots) * bytes, slots * bytes, slots * bytes);
        const u64 share = m_device.vram().limit(m_vramPool) / bytes;
        const u32 fits = share >= slots ? slots : (std::min)(slots, (std::max)(least, static_cast<u32>(share) / kStep * kStep));
        if (!m_pool.isValid() || !m_poolStreaming || fits == m_poolSlots) return fits;
        // Growing drops all pages and for some frames needs both pools: not again and again when others want the memory.
        if (fits > m_poolSlots && m_poolSlots >= least) return m_frame < m_growAfter ? m_poolSlots : fits;
        if (fits < m_poolSlots && m_poolSlots <= slots)
        {
            m_growAfter = m_frame + m_growPause;
            m_growPause = (std::min)(m_growPause * 2, 60u * kGrowPause);
        }
        return fits;
    }

    void ClusterStreamer::ensureFeedback()
    {
        if (m_feedbackPages >= m_pages.size()) return;
        u32 cap = 1024;
        while (cap < m_pages.size()) cap *= 2;
        if (m_feedback.isValid()) m_device.destroy(m_feedback);
        BufferDesc fb{};
        fb.size   = cap * 4ull;
        fb.stride = 0;
        fb.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
        fb.name   = "ClusterStreaming.Feedback";
        m_feedback = m_device.createBuffer(fb);
        for (auto& rb : m_feedbackReadback)
        {
            if (rb.isValid()) m_device.destroy(rb);
            BufferDesc bd{};
            bd.size   = cap * 4ull;
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = "ClusterStreaming.FeedbackReadback";
            rb = m_device.createBuffer(bd);
        }
        m_feedbackPending.fill(false);
        m_feedbackPages = cap;
    }

    // New pool: every page starts over; the roots (and, without streaming, all pages) are filled before the frame.
    void ClusterStreamer::rebuildPool(u32 slots)
    {
        submitCopies();
        completeCopies(true);
        m_dyingSlots = m_pool.isValid() ? m_poolSlots : 0;
        m_dyingUntil = m_frame + kMaxFramesInFlight + 6;  // the memory budget is asked every four frames
        if (m_pool.isValid()) m_device.destroy(m_pool);  // released once the frames in flight are done
        BufferDesc bd{};
        bd.size   = static_cast<u64>(slots) * kClusterPageBytes;
        bd.stride = 0;
        bd.usage  = BufferUsage::ShaderResource;
        bd.name   = "ClusterStreaming.Pool";
        m_pool          = m_device.createBuffer(bd);
        m_poolSlots     = slots;
        m_poolStreaming = m_settings.streaming;
        if (!m_staging)
        {
            const auto hp = heapProperties(D3D12_HEAP_TYPE_UPLOAD);
            const auto rd = bufferDesc(static_cast<u64>(kStagingPages) * kClusterPageBytes);
            checkHr(m_device.native()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                IID_PPV_ARGS(&m_staging)), "CreateCommittedResource(ClusterStaging)");
            m_staging->SetName(L"ClusterStreaming.Staging");
            const D3D12_RANGE none{ 0, 0 };
            checkHr(m_staging->Map(0, &none, reinterpret_cast<void**>(&m_stagingCpu)), "Map(ClusterStaging)");
            for (u32 i = 0; i < kStagingPages; ++i) m_freeStaging.push_back(kStagingPages - 1 - i);
        }

        ++m_generation;
        m_stats.peakUsedSlots = 0;
        m_reserved = 0;
        m_freeLater.clear();
        m_freeSlots.resize(slots);
        for (u32 i = 0; i < slots; ++i) m_freeSlots[i] = slots - 1 - i;
        for (Page& p : m_pages)
        {
            p.slot     = kInvalidIndex;
            p.state    = State::Absent;
            p.children = 0;
        }
        // Shadows cached with the old pool's cuts (page 0 spans the mesh).
        for (const Mesh& m : m_meshes) m_changes.push_back({ m.key, m_pages[m.firstPage].sphere, 3.0e38f });

        std::vector<u8> data;
        for (const Mesh& m : m_meshes)
        {
            u32 count = m.rootPages;
            const u8* src = m.rootData.data();
            if (!m_settings.streaming)
            {
                data.resize(static_cast<usize>(m.pageCount) * kClusterPageBytes);
                if (readStored(m.file, m.offset, data.size(), data.data()))
                {
                    count = m.pageCount;
                    src   = data.data();
                }
                else ACH_LOG_WARN("Clusters", "Could not read the pages of '{}'.", m.file.string());
            }
            for (u32 i = 0; i < count; ++i)
            {
                // Without streaming, a scene beyond the pool limit keeps its later meshes coarse.
                if (i >= m.rootPages && m_freeSlots.size() <= m_rootTotal && slots < m_pages.size()) break;
                if (m_freeSlots.empty()) break;
                if (!recordCopy(m.firstPage + i, src + static_cast<usize>(i) * kClusterPageBytes))
                {
                    submitCopies();
                    completeCopies(true);
                    (void)recordCopy(m.firstPage + i, src + static_cast<usize>(i) * kClusterPageBytes);
                }
            }
        }
        submitCopies();
        completeCopies(true);
        ACH_LOG_INFO("Clusters", "Page pool: {} slots ({:.0f} MiB) for {} pages ({:.0f} MiB) of {} meshes, {} root pages; streaming {}.", slots,
            slots / 8.0, m_pages.size(), m_pages.size() / 8.0, m_meshes.size(), m_rootTotal, m_settings.streaming ? "on" : "off");
    }

    bool ClusterStreamer::recordCopy(u32 page, const u8* data)
    {
        if (m_freeStaging.empty()) return false;
        Page& p = m_pages[page];
        const u32 staging = m_freeStaging.back();
        m_freeStaging.pop_back();
        p.slot = m_freeSlots.back();
        m_freeSlots.pop_back();
        if (p.state == State::Absent)
            for (u32 d = 0; d < p.dependencyCount; ++d) ++m_pages[m_dependencies[p.firstDependency + d]].children;
        p.state = State::Copying;
        std::memcpy(m_stagingCpu + static_cast<usize>(staging) * kClusterPageBytes, data, kClusterPageBytes);
        if (!m_copyList) m_copyList = m_device.copyQueue().acquireList();
        m_copyList->native()->CopyBufferRegion(m_device.get(m_pool).resource.Get(), static_cast<u64>(p.slot) * kClusterPageBytes, m_staging.Get(),
            static_cast<u64>(staging) * kClusterPageBytes, kClusterPageBytes);
        m_recorded.push_back({ {}, page, staging });
        m_stats.bytesUploaded += kClusterPageBytes;
        return true;
    }

    void ClusterStreamer::submitCopies()
    {
        if (!m_copyList) return;
        const SyncPoint sp = m_device.copyQueue().submit(m_copyList);
        m_copyList = nullptr;
        for (Copy& c : m_recorded)
        {
            c.sync = sp;
            m_copies.push_back(c);
        }
        m_recorded.clear();
    }

    void ClusterStreamer::completeCopies(bool wait)
    {
        if (wait && !m_copies.empty()) m_device.copyQueue().waitIdle();
        SyncPoint last{};
        while (!m_copies.empty() && m_device.copyQueue().isComplete(m_copies.front().sync.value))
        {
            const Copy c = m_copies.front();
            m_copies.pop_front();
            m_freeStaging.push_back(c.staging);
            m_pages[c.page].state = State::Loaded;
            last = c.sync;
            ++m_stats.pagesLoaded;
        }
        // Already complete: this only orders the graphics queue after the copy.
        if (last.isValid()) m_device.graphicsQueue().waitFor(last);
        publish();
    }

    // Loaded -> Resident once every dependency is resident (dependencies have lower indices: one pass is enough).
    void ClusterStreamer::publish()
    {
        for (u32 i = 0; i < m_pages.size(); ++i)
        {
            Page& p = m_pages[i];
            if (p.state != State::Loaded) continue;
            bool ready = true;
            for (u32 d = 0; ready && d < p.dependencyCount; ++d) ready = m_pages[m_dependencies[p.firstDependency + d]].state == State::Resident;
            if (!ready) continue;
            p.state = State::Resident;
            if (p.wantedMs != 0) m_stats.latency.add(static_cast<f32>(steadyMs() - p.wantedMs));
            p.wantedMs = 0;
            if (!p.root) m_changes.push_back({ m_meshes[p.mesh].key, p.sphere, p.maxError });
        }
    }

    void ClusterStreamer::setAbsent(u32 page)
    {
        Page& p = m_pages[page];
        p.state = State::Absent;
        p.slot  = kInvalidIndex;
        for (u32 d = 0; d < p.dependencyCount; ++d) --m_pages[m_dependencies[p.firstDependency + d]].children;
    }

    void ClusterStreamer::consumeFeedback(u32 frameSlot)
    {
        if (!m_feedbackPending[frameSlot]) return;
        m_feedbackPending[frameSlot] = false;
        const Buffer& rb = m_device.get(m_feedbackReadback[frameSlot]);
        if (!rb.mapped) return;
        const u32* data = reinterpret_cast<const u32*>(rb.mapped);
        for (u32 i = 0; i < m_pages.size(); ++i) m_pages[i].priority = data[i] <= 2 * kPriorityOnScreen ? data[i] : 0;
        m_stats.requestedPages = m_stats.missingPages = m_stats.missingOnScreen = 0;
        // A page is at least as important as the pages that need it (they come later).
        for (u32 i = static_cast<u32>(m_pages.size()); i-- > 0;)
        {
            Page& p = m_pages[i];
            if (p.priority == 0) continue;
            if (p.state != State::Resident && p.priority > kPriorityOnScreen && (p.wantedMs == 0 || m_frame - p.lastRequest > 30)) p.wantedMs = steadyMs();
            p.lastRequest = m_frame;
            for (u32 d = 0; d < p.dependencyCount; ++d)
            {
                Page& q = m_pages[m_dependencies[p.firstDependency + d]];
                q.priority = (std::max)(q.priority, p.priority);
            }
            ++m_stats.requestedPages;
            if (p.state == State::Resident) continue;
            ++m_stats.missingPages;
            if (p.priority > kPriorityOnScreen) ++m_stats.missingOnScreen;
        }
    }

    // Frees one slot (reusable a few frames later) for `forPage`.
    bool ClusterStreamer::makeRoom(u32 forPage)
    {
        if (!m_victimsValid)
        {
            m_victimsValid = true;
            m_victims.clear();
            for (u32 i = 0; i < m_pages.size(); ++i)
                if (const Page& p = m_pages[i]; !p.root && p.children == 0 && (p.state == State::Resident || p.state == State::Loaded)) m_victims.push_back(i);
            // Best victim last: unrequested pages by age, then requested ones by importance.
            std::sort(m_victims.begin(), m_victims.end(), [&](u32 a, u32 b) {
                const Page& x = m_pages[a];
                const Page& y = m_pages[b];
                const bool ux = x.lastRequest + m_settings.keepFrames < m_frame, uy = y.lastRequest + m_settings.keepFrames < m_frame;
                if (ux != uy) return uy;
                if (ux && x.lastRequest != y.lastRequest) return x.lastRequest > y.lastRequest;
                if (x.priority != y.priority) return x.priority > y.priority;
                return a < b;
            });
        }
        while (!m_victims.empty())
        {
            const u32 v = m_victims.back();
            Page& p = m_pages[v];
            if (p.children != 0 || p.slot == kInvalidIndex)  // became a dependency of a page requested this frame
            {
                m_victims.pop_back();
                continue;
            }
            const bool unused = p.lastRequest + m_settings.keepFrames < m_frame;
            if (!unused && p.priority + kPriorityStep >= m_pages[forPage].priority) return false;  // the rest matters more
            m_victims.pop_back();
            if (p.state == State::Resident) m_changes.push_back({ m_meshes[p.mesh].key, p.sphere, p.maxError });
            m_freeLater.push_back({ m_frame, p.slot });
            setAbsent(v);
            ++m_stats.pagesEvicted;
            return true;
        }
        return false;
    }

    void ClusterStreamer::issueIo()
    {
        std::vector<u32>& wanted = m_wanted;
        wanted.clear();
        for (u32 i = 0; i < m_pages.size(); ++i)
            if (const Page& p = m_pages[i]; p.state == State::Absent && p.priority > 0 && m_frame >= p.blockedUntil) wanted.push_back(i);
        if (wanted.empty()) return;
        std::sort(wanted.begin(), wanted.end(), [&](u32 a, u32 b) {
            return m_pages[a].priority != m_pages[b].priority ? m_pages[a].priority > m_pages[b].priority : a < b;
        });
        for (u32 i : wanted)
        {
            if (m_reserved + m_copies.size() + m_recorded.size() >= kMaxInFlight) break;
            Page& p = m_pages[i];
            bool ready = true;
            for (u32 d = 0; ready && d < p.dependencyCount; ++d) ready = m_pages[m_dependencies[p.firstDependency + d]].state != State::Absent;
            if (!ready) continue;
            // Hold the dependencies first, so making room can't take them.
            for (u32 d = 0; d < p.dependencyCount; ++d) ++m_pages[m_dependencies[p.firstDependency + d]].children;
            if (m_reserved >= m_freeSlots.size() + m_freeLater.size() && !makeRoom(i))
            {
                for (u32 d = 0; d < p.dependencyCount; ++d) --m_pages[m_dependencies[p.firstDependency + d]].children;
                break;  // everything after this one matters less
            }
            p.state = State::Reading;
            ++m_reserved;
            const Mesh& m = m_meshes[p.mesh];
            m_io.request(m_channel, (static_cast<u64>(m_generation) << 32) | i, m.file, m.offset + static_cast<u64>(i - m.firstPage) * kClusterPageBytes,
                kClusterPageBytes);
        }
    }

    void ClusterStreamer::drainIo()
    {
        const u32 limit = (std::max)(m_settings.uploadMBPerFrame, 1u) * 8u;  // pages
        AsyncFileReader::Result r;
        for (u32 n = 0; n < limit && m_io.poll(m_channel, r);)
        {
            if (static_cast<u32>(r.user >> 32) != m_generation) continue;  // for a pool that is gone
            const u32 page = static_cast<u32>(r.user);
            if (!r.ok)
            {
                ACH_LOG_WARN("Clusters", "Page read failed: '{}' page {}.", m_meshes[m_pages[page].mesh].file.string(), page - m_meshes[m_pages[page].mesh].firstPage);
                --m_reserved;
                setAbsent(page);
                m_pages[page].blockedUntil = m_frame + 600;
                continue;
            }
            if (m_freeSlots.empty() || !recordCopy(page, r.data.data()))
            {
                m_io.putBack(m_channel, std::move(r));  // a slot or staging room comes free in a few frames
                break;
            }
            --m_reserved;
            ++n;
        }
    }

    void ClusterStreamer::update()
    {
        m_changes.clear();
        if (m_pages.empty()) return;
        ACH_PROFILE_SCOPE("Cluster Streaming");
        m_frame = m_device.frameIndex();
        m_victimsValid = false;

        ensureFeedback();
        const u32 slots = wantedPoolPages();
        if (!m_pool.isValid() || slots != m_poolSlots || m_poolStreaming != m_settings.streaming) rebuildPool(slots);
        const auto t0 = std::chrono::steady_clock::now();
        while (!m_freeLater.empty() && m_frame >= m_freeLater.front().frame + kMaxFramesInFlight + 1)
        {
            m_freeSlots.push_back(m_freeLater.front().slot);
            m_freeLater.pop_front();
        }
        completeCopies(false);
        consumeFeedback(m_device.frameSlot());
        if (m_settings.streaming)
        {
            drainIo();
            issueIo();
            submitCopies();
        }

        // The table this frame reads, and the check that no resident page misses a dependency.
        m_table.resize(m_pages.size());
        m_stats.residentPages = 0;
        for (u32 i = 0; i < m_pages.size(); ++i)
        {
            const Page& p = m_pages[i];
            const bool in = p.state == State::Resident;
            m_table[i] = in ? p.slot : kInvalidIndex;
            if (!in) continue;
            ++m_stats.residentPages;
            for (u32 d = 0; d < p.dependencyCount; ++d)
                if (m_pages[m_dependencies[p.firstDependency + d]].state != State::Resident) ++m_stats.violations;
        }
        m_tableSrv = m_device.uploadFrameStructured(m_table.data(), static_cast<u32>(m_table.size()));

        m_cpuTotalMs += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_stats.cpuMs         = m_cpuTotalMs / static_cast<f64>(++m_cpuSamples);
        m_stats.meshes        = static_cast<u32>(m_meshes.size());
        m_stats.pages         = static_cast<u32>(m_pages.size());
        m_stats.rootPages     = m_rootTotal;
        m_stats.poolPages     = m_poolSlots;
        m_stats.usedSlots     = m_poolSlots - static_cast<u32>(m_freeSlots.size());
        m_stats.peakUsedSlots = (std::max)(m_stats.peakUsedSlots, m_stats.usedSlots);
        m_stats.inFlight      = m_reserved + static_cast<u32>(m_copies.size());
        m_stats.poolBytes     = static_cast<u64>(m_poolSlots) * kClusterPageBytes;
        m_stats.totalBytes    = static_cast<u64>(m_pages.size()) * kClusterPageBytes;
    }
}
