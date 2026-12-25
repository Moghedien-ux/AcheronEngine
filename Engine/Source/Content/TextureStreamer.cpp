#include <Acheron/Content/TextureStreamer.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <algorithm>
#include <cstring>
#include <fstream>

namespace acheron::content
{
    using namespace gfx;

    namespace
    {
        constexpr u64 alignUp(u64 v, u64 a) { return (v + a - 1) & ~(a - 1); }
    }

    TextureStreamer::TextureStreamer(GfxDevice& device, AsyncFileReader& io)
        : m_device(device), m_io(io), m_ioChannel(io.openChannel()), m_tileChannel(io.openChannel())
    {
        D3D12_FEATURE_DATA_D3D12_OPTIONS o{};
        if (SUCCEEDED(device.native()->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof(o))))
        {
            // Tier 2: LOD clamp in shaders + defined (zero) reads of unmapped tiles.
            m_reserved = o.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_2;
        }

        BufferDesc fb{};
        fb.size   = (kMaxTextures + kMaxTileCells) * 4ull;
        fb.stride = 0;
        fb.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
        fb.name   = "Streaming.Feedback";
        m_feedback = device.createBuffer(fb);
        for (auto& rb : m_feedbackReadback)
        {
            BufferDesc bd{};
            bd.size   = (kMaxTextures + kMaxTileCells) * 4ull;
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = "Streaming.FeedbackReadback";
            rb = device.createBuffer(bd);
        }

        const auto hp = heapProperties(D3D12_HEAP_TYPE_UPLOAD);
        const auto bd = bufferDesc(kStagingSize);
        checkHr(device.native()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
            IID_PPV_ARGS(&m_staging)), "CreateCommittedResource(StreamingStaging)");
        m_staging->SetName(L"Streaming.Staging");
        const D3D12_RANGE none{ 0, 0 };
        checkHr(m_staging->Map(0, &none, reinterpret_cast<void**>(&m_stagingCpu)), "Map(StreamingStaging)");

        m_vramPool = device.vram().addPool("Streamed textures", 1);
        ACH_LOG_INFO("Streaming", "Texture streamer ready: {} (budget {} MiB, cache '{}').",
            m_reserved ? "reserved resources, 64 KiB tiles" : "tiled resources tier < 2, textures fully resident",
            m_settings.budgetMB, derivedDataDirectory().string());
    }

    TextureStreamer::~TextureStreamer()
    {
        submitCopies();
        m_device.copyQueue().waitIdle();
        m_device.graphicsQueue().waitIdle();
        for (Texture& t : m_textures)
        {
            if (t.handle.isValid()) m_device.destroy(t.handle);
        }
        for (auto& h : m_heaps) m_device.deferRelease(ComPtr<IUnknown>(h));
        m_device.destroy(m_feedback);
        for (auto& rb : m_feedbackReadback) m_device.destroy(rb);
        if (m_staging) m_staging->Unmap(0, nullptr);
        m_device.deferRelease(ComPtr<IUnknown>(m_staging));
    }

    // =================================================================================
    // Registration
    // =================================================================================
    u32 TextureStreamer::add(const std::filesystem::path& cookedFile, const std::string& name, u64 base, u64 length)
    {
        if (m_textures.size() >= kMaxTextures)
        {
            ACH_LOG_WARN("Streaming", "Texture limit ({}) reached; '{}' not loaded.", kMaxTextures, name);
            return kInvalidIndex;
        }
        Texture t{};
        if (!readCookedHeader(cookedFile, t.header, base, length))
        {
            ACH_LOG_WARN("Streaming", "Invalid cooked texture '{}'.", cookedFile.string());
            return kInvalidIndex;
        }
        t.name     = name;
        t.file     = cookedFile;
        t.mipCount = t.header.mipCount;

        TextureDesc td{};
        td.width     = t.header.width;
        td.height    = t.header.height;
        td.mipLevels = static_cast<u16>(t.mipCount);
        td.format    = static_cast<DXGI_FORMAT>(t.header.format);
        td.usage     = TextureUsage::ShaderResource;
        td.name      = name;

        const u32 slot = static_cast<u32>(m_textures.size());
        if (m_reserved)
        {
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rd.Width            = td.width;
            rd.Height           = td.height;
            rd.DepthOrArraySize = 1;
            rd.MipLevels        = td.mipLevels;
            rd.Format           = td.format;
            rd.SampleDesc       = { 1, 0 };
            rd.Layout           = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE;
            rd.Flags            = D3D12_RESOURCE_FLAG_NONE;
            ComPtr<ID3D12Resource> res;
            if (FAILED(m_device.native()->CreateReservedResource(&rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res))))
            {
                ACH_LOG_WARN("Streaming", "CreateReservedResource failed for '{}'.", name);
                return kInvalidIndex;
            }
            res->SetName(std::wstring(name.begin(), name.end()).c_str());

            UINT numTiles = 0, numSub = t.mipCount;
            D3D12_PACKED_MIP_INFO packed{};
            D3D12_TILE_SHAPE shape{};
            m_device.native()->GetResourceTiling(res.Get(), &numTiles, &packed, &shape, &numSub, 0, t.tiling.data());
            t.tailMip     = packed.NumStandardMips;
            t.packedTiles = packed.NumTilesForPackedMips;
            t.resource    = res;
            t.reserved    = true;
            t.handle      = m_device.registerExternalTexture(res, td, D3D12_RESOURCE_STATE_COMMON);
        }
        else
        {
            t.handle   = m_device.createTexture(td);
            t.resource = m_device.get(t.handle).resource;
            t.tailMip  = 0;
        }
        t.srv      = m_device.get(t.handle).srv;
        t.resident = t.mipCount;
        t.wanted   = t.tailMip;
        t.lastFineFrame = m_frame;
        if (t.reserved)  // whole mips go through the staging ring in one piece
        {
            while (t.finest < t.tailMip && t.header.mips[t.finest].size > kStagingSize / 2) ++t.finest;
        }
        m_textures.push_back(std::move(t));
        if (m_reserved) addTileSet(slot);
        if (const Texture& a = m_textures[slot]; a.finest > 0 && a.tileSet == kInvalidIndex)
            ACH_LOG_WARN("Streaming", "'{}' is too large to stream whole mips finer than {}; import it again to cook it as tiles.", name, a.finest);
        loadTailSync(slot);
        return slot;
    }

    bool TextureStreamer::writePakTexture(u32 slot, std::ostream& out) const
    {
        const Texture& t = m_textures.at(slot);
        auto header = t.header;
        u64 end = sizeof(header);
        for (u32 i = 0; i < header.mipCount; ++i)
        {
            auto& mip = header.mips[i];
            mip.offset = pakMipOffset(end, mip.tiled != 0);
            end = mip.offset + mip.size;
        }
        out.write(reinterpret_cast<const char*>(&header), sizeof(header));
        std::vector<char> buffer(1024 * 1024);
        end = sizeof(header);
        for (u32 i = 0; i < header.mipCount; ++i)
        {
            const auto& mip = header.mips[i];
            out.seekp(static_cast<std::streamoff>(mip.offset - end), std::ios::cur);
            for (usize left = mip.size; left;)
            {
                const usize n = (std::min)(left, buffer.size());
                if (!readStored(t.file, t.header.mips[i].offset + mip.size - left, n, buffer.data()) || !out.write(buffer.data(), static_cast<std::streamsize>(n))) return false;
                left -= n;
            }
            end = mip.offset + mip.size;
        }
        return true;
    }

    void TextureStreamer::loadTailSync(u32 slot)
    {
        Texture& t = m_textures[slot];
        const u32 first = t.reserved ? t.tailMip : 0u;
        const auto& h = t.header;
        const u64 offset = h.mips[first].offset;
        const u64 size   = h.mips[t.mipCount - 1].offset + h.mips[t.mipCount - 1].size - offset;
        std::vector<u8> data(size);
        if (!readStored(t.file, offset, size, data.data()))
        {
            ACH_LOG_WARN("Streaming", "Could not read the mip tail of '{}'.", t.file.string());
            return;
        }

        if (!t.reserved)
        {
            // Fallback: everything resident through the regular upload path.
            std::vector<SubresourceData> subs(t.mipCount);
            std::vector<std::vector<u8>> linear(t.mipCount);
            for (u32 m = 0; m < t.mipCount; ++m)
            {
                linear[m]          = linearMip(h, m, data.data() + (h.mips[m].offset - offset));
                subs[m].data       = linear[m].data();
                subs[m].rowPitch   = h.mips[m].rowPitch;
                subs[m].slicePitch = static_cast<u64>(h.mips[m].rowPitch) * h.mips[m].rows;
            }
            m_device.uploads().uploadTexture(t.handle, subs);
            t.resident      = 0;
            t.wanted        = 0;
            t.residentBytes = size;
            m_residentBytes += size;
            return;
        }

        if (first < t.mipCount && t.packedTiles > 0)
        {
            if (!allocateTiles(t.packedTiles, t.packed))
            {
                ACH_LOG_WARN("Streaming", "Tile pool exhausted while loading '{}'.", t.name);
                return;
            }
            mapTiles(t, t.tailMip, true, t.packed);
            t.residentBytes = static_cast<u64>(t.packedTiles) * kTileBytes;
            m_residentBytes += t.residentBytes;
        }
        if (first >= t.mipCount)
        {
            t.resident = t.mipCount;
            return;
        }
        if (!recordCopy(t, first, t.mipCount - first, data.data()))
        {
            // Staging ring full of in-flight work: flush and wait, then retry once.
            submitCopies();
            m_device.copyQueue().waitIdle();
            completeUploads();
            reclaimStaging();
            if (!recordCopy(t, first, t.mipCount - first, data.data()))
            {
                ACH_LOG_WARN("Streaming", "Staging ring too small for the mip tail of '{}'.", t.name);
                return;
            }
        }
        t.uploading = true;
        m_recorded.push_back({ {}, slot, first });
    }

    // =================================================================================
    // Tiles
    // =================================================================================
    u64 TextureStreamer::mipBytes(const Texture& t, u32 mip) const
    {
        if (!t.reserved) return 0;
        if (mip >= t.tailMip) return static_cast<u64>(t.packedTiles) * kTileBytes;
        const auto& s = t.tiling[mip];
        return static_cast<u64>(s.WidthInTiles) * s.HeightInTiles * s.DepthInTiles * kTileBytes;
    }

    bool TextureStreamer::allocateTiles(u32 count, std::vector<TileRef>& out)
    {
        out.clear();
        out.reserve(count);
        const u64 maxPoolTiles = maxPoolHeaps() * kTilesPerHeap;
        for (u32 h = 0; h < m_freeTiles.size() && out.size() < count; ++h)
        {
            if (h == m_drain) continue;
            auto& fl = m_freeTiles[h];
            while (!fl.empty() && out.size() < count)
            {
                out.push_back({ h, fl.back() });
                fl.pop_back();
            }
        }
        while (out.size() < count)
        {
            if (m_poolTiles + kTilesPerHeap > maxPoolTiles)
            {
                freeTiles(out);
                out.clear();
                return false;
            }
            D3D12_HEAP_DESC hd{};
            hd.SizeInBytes     = static_cast<u64>(kTilesPerHeap) * kTileBytes;
            hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
            hd.Alignment       = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
            hd.Flags           = D3D12_HEAP_FLAG_DENY_BUFFERS | D3D12_HEAP_FLAG_DENY_RT_DS_TEXTURES;
            ComPtr<ID3D12Heap> heap;
            if (FAILED(m_device.native()->CreateHeap(&hd, IID_PPV_ARGS(&heap))))
            {
                freeTiles(out);
                out.clear();
                return false;
            }
            heap->SetName(L"Streaming.TileHeap");
            u32 h = 0;
            while (h < m_heaps.size() && m_heaps[h]) ++h;  // the entry of a released heap
            if (h == m_heaps.size())
            {
                m_heaps.emplace_back();
                m_freeTiles.emplace_back();
            }
            m_heaps[h] = heap;
            std::vector<u32> fl(kTilesPerHeap);
            for (u32 i = 0; i < kTilesPerHeap; ++i) fl[i] = kTilesPerHeap - 1 - i;
            m_freeTiles[h] = std::move(fl);
            m_poolTiles += kTilesPerHeap;
            m_device.memory().reportExternal("Streaming.TileHeap", m_poolTiles * kTileBytes);
            auto& list = m_freeTiles[h];
            while (!list.empty() && out.size() < count)
            {
                out.push_back({ h, list.back() });
                list.pop_back();
            }
        }
        m_usedTiles += count;
        return true;
    }

    void TextureStreamer::freeTiles(const std::vector<TileRef>& tiles)
    {
        for (const TileRef& r : tiles) m_freeTiles[r.heap].push_back(r.index);
        m_usedTiles -= (std::min<u64>)(m_usedTiles, tiles.size());
    }

    void TextureStreamer::mapTiles(Texture& t, u32 subresource, bool packed, const std::vector<TileRef>& tiles)
    {
        ID3D12CommandQueue* q = m_device.copyQueue().native();
        const u32 widthInTiles = packed ? 1u : (std::max)(1u, t.tiling[subresource].WidthInTiles);
        for (u32 h = 0; h < m_heaps.size(); ++h)
        {
            std::vector<D3D12_TILED_RESOURCE_COORDINATE> coords;
            std::vector<D3D12_TILE_REGION_SIZE> sizes;
            std::vector<UINT> offsets, counts;
            std::vector<D3D12_TILE_RANGE_FLAGS> flags;
            for (u32 i = 0; i < tiles.size(); ++i)
            {
                if (tiles[i].heap != h) continue;
                D3D12_TILED_RESOURCE_COORDINATE c{};
                c.X = packed ? i : i % widthInTiles;
                c.Y = packed ? 0 : i / widthInTiles;
                c.Z = 0;
                c.Subresource = subresource;
                coords.push_back(c);
                sizes.push_back({ 1, FALSE, 1, 1, 1 });
                offsets.push_back(tiles[i].index);
                counts.push_back(1);
                flags.push_back(D3D12_TILE_RANGE_FLAG_NONE);
            }
            if (coords.empty()) continue;
            const UINT n = static_cast<UINT>(coords.size());
            q->UpdateTileMappings(t.resource.Get(), n, coords.data(), sizes.data(), m_heaps[h].Get(), n, flags.data(), offsets.data(),
                counts.data(), D3D12_TILE_MAPPING_FLAG_NONE);
        }
    }

    void TextureStreamer::unmapTiles(Texture& t, u32 subresource, bool packed, const std::vector<TileRef>& tiles)
    {
        if (tiles.empty()) return;
        const u32 widthInTiles = packed ? 1u : (std::max)(1u, t.tiling[subresource].WidthInTiles);
        std::vector<D3D12_TILED_RESOURCE_COORDINATE> coords(tiles.size());
        std::vector<D3D12_TILE_REGION_SIZE> sizes(tiles.size(), D3D12_TILE_REGION_SIZE{ 1, FALSE, 1, 1, 1 });
        for (u32 i = 0; i < tiles.size(); ++i)
        {
            coords[i].X = packed ? i : i % widthInTiles;
            coords[i].Y = packed ? 0 : i / widthInTiles;
            coords[i].Z = 0;
            coords[i].Subresource = subresource;
        }
        const D3D12_TILE_RANGE_FLAGS flag = D3D12_TILE_RANGE_FLAG_NULL;
        const UINT count = static_cast<UINT>(tiles.size());
        const UINT offset = 0;
        m_device.copyQueue().native()->UpdateTileMappings(t.resource.Get(), count, coords.data(), sizes.data(), nullptr, 1, &flag,
            &offset, &count, D3D12_TILE_MAPPING_FLAG_NONE);
    }

    // =================================================================================
    // Staging + copies
    // =================================================================================
    u64 TextureStreamer::allocateStaging(u64 size)
    {
        if (size > kStagingSize) return ~0ull;
        u64 start = alignUp(m_stagingWrite, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        const u64 ringOffset = start % kStagingSize;
        if (ringOffset + size > kStagingSize) start += kStagingSize - ringOffset;  // wrap
        if (start + size - m_stagingRead > kStagingSize) return ~0ull;
        m_stagingWrite = start + size;
        return start % kStagingSize;
    }

    void TextureStreamer::reclaimStaging()
    {
        while (!m_stagingInFlight.empty() && m_device.copyQueue().isComplete(m_stagingInFlight.front().sync.value))
        {
            m_stagingRead = (std::max)(m_stagingRead, m_stagingInFlight.front().end);
            m_stagingInFlight.pop_front();
        }
        if (m_stagingInFlight.empty() && !m_copyList) m_stagingRead = m_stagingWrite;
    }

    bool TextureStreamer::recordCopy(Texture& t, u32 firstMip, u32 count, const u8* data)
    {
        const D3D12_RESOURCE_DESC rd = t.resource->GetDesc();
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layouts(count);
        std::vector<UINT> numRows(count);
        std::vector<UINT64> rowSizes(count);
        UINT64 total = 0;
        m_device.native()->GetCopyableFootprints(&rd, firstMip, count, 0, layouts.data(), numRows.data(), rowSizes.data(), &total);
        const u64 base = allocateStaging(total);
        if (base == ~0ull) return false;

        if (!m_copyList) m_copyList = m_device.copyQueue().acquireList();
        for (u32 i = 0; i < count; ++i)
        {
            const auto& mip = t.header.mips[firstMip + i];
            const u8* src = data + (mip.offset - t.header.mips[firstMip].offset);
            u8* dst = m_stagingCpu + base + layouts[i].Offset;
            std::vector<u8> linear;
            if (mip.tiled) linear = linearMip(t.header, firstMip + i, src);
            const u8* from = mip.tiled ? linear.data() : src;
            const u32 rows = (std::min)(numRows[i], mip.rows);
            const u64 rowBytes = (std::min<u64>)(rowSizes[i], mip.rowPitch);
            for (u32 r = 0; r < rows; ++r)
            {
                std::memcpy(dst + static_cast<u64>(r) * layouts[i].Footprint.RowPitch, from + static_cast<u64>(r) * mip.rowPitch, rowBytes);
            }

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource        = t.resource.Get();
            dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = firstMip + i;
            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource       = m_staging.Get();
            srcLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint = layouts[i];
            srcLoc.PlacedFootprint.Offset += base;
            m_copyList->native()->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        }
        m_stats.bytesUploaded += total;
        return true;
    }

    void TextureStreamer::submitCopies()
    {
        if (!m_copyList) return;
        const SyncPoint sp = m_device.copyQueue().submit(m_copyList);
        m_copyList = nullptr;
        m_stagingInFlight.push_back({ sp, m_stagingWrite });
        for (Upload& u : m_recorded)
        {
            u.sync = sp;
            m_uploads.push_back(u);
        }
        m_recorded.clear();
    }

    void TextureStreamer::completeUploads()
    {
        SyncPoint lastDone{};
        while (!m_uploads.empty() && m_device.copyQueue().isComplete(m_uploads.front().sync.value))
        {
            const Upload u = m_uploads.front();
            m_uploads.pop_front();
            lastDone = u.sync;
            if (u.mip & kTileUpload)
            {
                TileSet& s = m_tileSets[m_textures[u.slot].tileSet];
                Tile& tile = s.tiles[u.mip & ~kTileUpload];
                tile.state = TileState::Resident;
                if (tile.wantedMs != 0) m_stats.tileLatency.add(static_cast<f32>(m_nowMs - tile.wantedMs));
                tile.wantedMs = 0;
                s.dirty = true;
                ++m_stats.tilesLoaded;
                m_stats.lastActivityFrame = m_frame;
                continue;
            }
            Texture& t = m_textures[u.slot];
            t.uploading = false;
            t.resident  = u.mip;
            ++m_stats.mipsLoaded;
            m_stats.lastActivityFrame = m_frame;
        }
        // Formal cross-queue ordering for the newly visible mips (already complete: free).
        if (lastDone.isValid()) m_device.graphicsQueue().waitFor(lastDone);
    }

    // =================================================================================
    // Feedback -> wanted mips
    // =================================================================================
    void TextureStreamer::consumeFeedback(u32 frameSlot)
    {
        m_feedbackThisFrame = false;
        if (!m_feedbackPending[frameSlot]) return;
        m_feedbackPending[frameSlot] = false;
        const Buffer& rb = m_device.get(m_feedbackReadback[frameSlot]);
        if (!rb.mapped) return;
        const u32* data = reinterpret_cast<const u32*>(rb.mapped);
        for (u32 i = 0; i < m_textures.size(); ++i)
        {
            const u32 v = data[i];
            m_textures[i].requested = (v > 0 && v <= kCookedMaxMips) ? kCookedMaxMips - v : kCookedMaxMips;
        }
        m_feedbackThisFrame = true;
    }

    void TextureStreamer::updateWanted()
    {
        for (Texture& t : m_textures)
        {
            if (!t.reserved || (t.tileSet != kInvalidIndex && m_tileSets[t.tileSet].active)) continue;
            u32 target = t.tailMip;
            if (!m_settings.streaming)
            {
                target = 0;
            }
            else if (!m_feedbackThisFrame && t.pinned == kCookedMaxMips)
            {
                continue;
            }
            else if (m_feedbackThisFrame && t.requested < kCookedMaxMips)
            {
                const i32 m = static_cast<i32>(t.requested) + m_settings.mipBias;
                target = static_cast<u32>(std::clamp(m, 0, static_cast<i32>(t.tailMip)));
                t.lastSeenFrame = m_frame;
            }

            if (t.pinned < kCookedMaxMips)
            {
                target = (std::min)({ target, t.pinned, t.tailMip });
                t.lastSeenFrame = m_frame;
            }

            target = (std::max)(target, t.finest);
            if (target <= t.wanted)
            {
                t.wanted = target;
                t.lastFineFrame = m_frame;
            }
            else if (m_frame - t.lastFineFrame > m_settings.keepFrames)
            {
                ++t.wanted;  // relax one mip at a time
                t.lastFineFrame = m_frame;
            }
        }
    }

    // =================================================================================
    // Eviction
    // =================================================================================
    void TextureStreamer::evictMip(u32 slot)
    {
        Texture& t = m_textures[slot];
        const u32 m = t.resident;
        Eviction e{};
        e.frame = m_frame;
        e.slot  = slot;
        e.mip   = m;
        e.tiles = std::move(t.tiles[m]);
        t.tiles[m].clear();
        const u64 bytes = mipBytes(t, m);
        t.resident = m + 1;
        t.residentBytes -= (std::min)(t.residentBytes, bytes);
        m_residentBytes -= (std::min)(m_residentBytes, bytes);
        m_evictions.push_back(std::move(e));
        ++m_stats.mipsEvicted;
        m_stats.lastActivityFrame = m_frame;
    }

    bool TextureStreamer::evictOne(u32 exceptSlot)
    {
        // Least recently requested texture that holds mips finer than it wants.
        u32 best = kInvalidIndex;
        u64 bestSeen = ~0ull;
        for (u32 i = 0; i < m_textures.size(); ++i)
        {
            const Texture& t = m_textures[i];
            if (i == exceptSlot || !t.reserved || t.uploading || t.resident >= t.tailMip || t.resident >= t.wanted) continue;
            if (t.lastSeenFrame < bestSeen)
            {
                bestSeen = t.lastSeenFrame;
                best = i;
            }
        }
        if (best == kInvalidIndex) return evictTiles(16, 0) > 0;
        evictMip(best);
        return true;
    }

    // ---- T15.5: share of the video memory ---------------------------------------------------
    u64 TextureStreamer::maxPoolHeaps() const
    {
        constexpr u64 kHeapBytes = static_cast<u64>(kTilesPerHeap) * kTileBytes;
        const u64 most  = ((static_cast<u64>(m_settings.budgetMB) << 20) + kHeapBytes - 1) / kHeapBytes + 4;
        const u64 limit = m_device.vram().limit(m_vramPool);
        return limit == ~0ull ? most : std::clamp<u64>(limit / kHeapBytes, 1, most);
    }

    u64 TextureStreamer::budgetBytes() const
    {
        // Tiles come back some frames after their eviction, so the pool keeps a little more than is resident.
        const u64 pool = maxPoolHeaps() * kTilesPerHeap * kTileBytes;
        return (std::min)(static_cast<u64>(m_settings.budgetMB) << 20, pool - (std::min<u64>)(pool / 4, 64ull << 20));
    }

    void TextureStreamer::reportMemory()
    {
        if (!m_reserved) return;
        constexpr u64 kHeapBytes = static_cast<u64>(kTilesPerHeap) * kTileBytes;
        u64 tails = 0;
        for (const Texture& t : m_textures) tails += t.packed.size() * static_cast<u64>(kTileBytes);
        const u64 most = (static_cast<u64>(m_settings.budgetMB) << 20) + 4 * kHeapBytes;
        m_device.vram().report(m_vramPool, m_poolTiles * kTileBytes, alignUp(tails + tails / 2 + 1, kHeapBytes), alignUp(m_wantedBytes + m_wantedBytes / 4 + 1, kHeapBytes), most);
        m_device.memory().reportExternal("Streaming.TileHeap", m_poolTiles * kTileBytes);
    }

    bool TextureStreamer::evictFinest()
    {
        u32 best = kInvalidIndex;
        u64 most = 0;
        for (u32 i = 0; i < m_textures.size(); ++i)
        {
            const Texture& t = m_textures[i];
            if (!t.reserved || t.uploading || t.resident >= t.tailMip || t.tiles[t.resident].empty()) continue;
            if (const u64 b = mipBytes(t, t.resident); b > most)
            {
                most = b;
                best = i;
            }
        }
        if (best == kInvalidIndex) return false;
        evictMip(best);
        m_textures[best].blockedUntil = m_frame + 30;
        return true;
    }

    void TextureStreamer::trimPool()
    {
        m_drain = kInvalidIndex;
        const bool over = m_poolTiles > maxPoolHeaps() * kTilesPerHeap;
        u32 heaps = 0, empty = kInvalidIndex;
        for (u32 h = 0; h < m_heaps.size(); ++h)
        {
            if (!m_heaps[h]) continue;
            ++heaps;
            if (m_freeTiles[h].size() == kTilesPerHeap) empty = h;
        }
        if (empty == kInvalidIndex) m_emptySince = m_frame;
        if (heaps <= 1) return;
        if (empty != kInvalidIndex && (over || m_frame > m_emptySince + 600))
        {
            m_device.deferRelease(gfx::ComPtr<IUnknown>(m_heaps[empty]));
            m_heaps[empty].Reset();
            m_freeTiles[empty].clear();
            m_poolTiles -= kTilesPerHeap;
            m_emptySince = m_frame;
            return;
        }
        if (!over) return;

        // Empty the least used heap. The packed tails stay where they are, so a heap that holds one cannot go.
        std::vector<u8> pinned(m_heaps.size(), 0);
        for (const Texture& t : m_textures)
            for (const TileRef& r : t.packed) pinned[r.heap] = 1;
        for (u32 h = 0; h < m_heaps.size(); ++h)
            if (m_heaps[h] && !pinned[h] && (m_drain == kInvalidIndex || m_freeTiles[h].size() > m_freeTiles[m_drain].size())) m_drain = h;
        if (m_drain == kInvalidIndex) return;
        for (u32 i = 0; i < m_textures.size(); ++i)
        {
            Texture& t = m_textures[i];
            if (!t.reserved || t.uploading) continue;
            u32 last = kInvalidIndex;  // coarsest mip in that heap; finer ones cannot stay without it
            for (u32 m = t.resident; m < t.tailMip; ++m)
                if (std::any_of(t.tiles[m].begin(), t.tiles[m].end(), [&](const TileRef& r) { return r.heap == m_drain; })) last = m;
            while (last != kInvalidIndex && t.resident <= last && !t.tiles[t.resident].empty()) evictMip(i);
        }
        for (u32 s = 0; s < m_tileSets.size(); ++s)
            for (u32 k = 0; k < m_tileSets[s].tiles.size(); ++k)
                if (const Tile& t = m_tileSets[s].tiles[k]; t.state == TileState::Resident && t.ref.heap == m_drain) evictTile(s, k);
    }

    void TextureStreamer::processEvictions(bool force)
    {
        while (!m_evictions.empty())
        {
            Eviction& e = m_evictions.front();
            // Frames recorded before the clamp was raised must have finished on the GPU.
            if (!force && m_frame < e.frame + kMaxFramesInFlight + 1) break;
            Texture& t = m_textures[e.slot];
            // If the mip was streamed back in meanwhile it owns new tiles: leave its mapping.
            if (t.tiles[e.mip].empty()) unmapTiles(t, e.mip, false, e.tiles);
            freeTiles(e.tiles);
            m_evictions.pop_front();
        }
    }

    // =================================================================================
    // IO
    // =================================================================================
    void TextureStreamer::issueIo()
    {
        constexpr u32 kMaxIoInFlight = 32;
        constexpr u64 kMaxIoBytes    = 192ull << 20;
        const u64 budget = budgetBytes();

        std::vector<u32> candidates;
        for (u32 i = 0; i < m_textures.size(); ++i)
        {
            const Texture& t = m_textures[i];
            if (!t.reserved || t.ioPending || t.uploading || t.resident == 0 || t.resident > t.mipCount) continue;
            if (t.resident >= t.mipCount) continue;  // tail not resident yet
            if (t.wanted >= t.resident || m_frame < t.blockedUntil) continue;
            candidates.push_back(i);
        }
        std::sort(candidates.begin(), candidates.end(), [&](u32 a, u32 b) {
            const Texture& ta = m_textures[a];
            const Texture& tb = m_textures[b];
            const u32 da = ta.resident - ta.wanted, db = tb.resident - tb.wanted;
            if (da != db) return da > db;
            return ta.lastSeenFrame > tb.lastSeenFrame;
        });

        u64 evictable = 0;
        for (const Texture& t : m_textures)
        {
            for (u32 m = t.resident; m < t.wanted && m < t.tailMip; ++m) evictable += mipBytes(t, m);
        }
        for (const TileSet& s : m_tileSets)
        {
            if (candidates.empty()) break;
            for (const Tile& t : s.tiles) evictable += t.state == TileState::Resident && m_frame - t.lastWanted > tileKeepFrames() ? kTileBytes : 0u;
        }

        u32 limited = 0;
        for (u32 slot : candidates)
        {
            if (m_ioInFlight >= kMaxIoInFlight || m_ioBytesInFlight >= kMaxIoBytes) break;
            Texture& t = m_textures[slot];
            const u32 mip = t.resident - 1;
            const u64 bytes = mipBytes(t, mip);
            if (m_residentBytes + m_evictingBytes + m_ioBytesInFlight + static_cast<u64>(m_tilesLoading) * kTileBytes + bytes > budget + evictable)
            {
                t.blockedUntil = m_frame + 30;
                ++limited;
                continue;
            }
            t.ioPending = true;
            ++m_ioInFlight;
            m_ioBytesInFlight += bytes;
            m_io.request(m_ioChannel, (static_cast<u64>(slot) << 32) | mip, t.file, t.header.mips[mip].offset, static_cast<u32>(t.header.mips[mip].size));
        }
        m_stats.budgetLimited += limited;
    }

    void TextureStreamer::drainIo()
    {
        const u64 budget = budgetBytes();
        const u64 uploadLimit = static_cast<u64>((std::max)(m_settings.uploadMBPerFrame, 1u)) << 20;
        u64 uploaded = 0;
        for (;;)
        {
            if (uploaded >= uploadLimit) break;
            AsyncFileReader::Result res;
            if (!m_io.poll(m_ioChannel, res)) break;
            const u32 slot = static_cast<u32>(res.user >> 32), mip = static_cast<u32>(res.user);
            Texture& t = m_textures[slot];
            const u64 bytes = mipBytes(t, mip);
            auto finishIo = [&] {
                t.ioPending = false;
                --m_ioInFlight;
                m_ioBytesInFlight -= (std::min)(m_ioBytesInFlight, bytes);
            };
            if (!res.ok)
            {
                ACH_LOG_WARN("Streaming", "Read failed: '{}' mip {}.", t.file.string(), mip);
                finishIo();
                t.blockedUntil = m_frame + 600;
                continue;
            }
            // Stale (residency changed meanwhile) or no longer wanted.
            if (mip + 1 != t.resident || mip < t.wanted)
            {
                finishIo();
                continue;
            }
            while (m_residentBytes + bytes > budget && evictOne(slot)) {}
            if (m_residentBytes + bytes > budget)
            {
                finishIo();
                t.blockedUntil = m_frame + 30;
                continue;
            }
            const auto& s = t.tiling[mip];
            const u32 tileCount = s.WidthInTiles * s.HeightInTiles * s.DepthInTiles;
            std::vector<TileRef> tiles;
            if (!allocateTiles(tileCount, tiles))
            {
                finishIo();
                t.blockedUntil = m_frame + 30;
                continue;
            }
            mapTiles(t, mip, false, tiles);
            if (!recordCopy(t, mip, 1, res.data.data()))
            {
                // Staging ring busy: undo and retry next frame.
                unmapTiles(t, mip, false, tiles);
                freeTiles(tiles);
                m_io.putBack(m_ioChannel, std::move(res));
                break;
            }
            finishIo();
            t.tiles[mip] = std::move(tiles);
            t.uploading = true;
            t.residentBytes += bytes;
            m_residentBytes += bytes;
            m_recorded.push_back({ {}, slot, mip });
            uploaded += bytes;
        }
    }

    // =================================================================================
    // Per frame
    // =================================================================================
    void TextureStreamer::update()
    {
        ACH_PROFILE_SCOPE("Streaming");  // T17.5: IO reads + mip uploads + possible copy-queue waits
        m_frame = m_device.frameIndex();
        m_nowMs = steadyMs();
        const u32 frameSlot = m_device.frameSlot();

        m_stats.budgetLimited = 0;
        reclaimStaging();
        completeUploads();
        consumeFeedback(frameSlot);
        updateWanted();
        processEvictions(false);

        if (m_reserved)
        {
            // Over budget (budget lowered or wants changed): drop unwanted fine mips.
            const u64 budget = budgetBytes();
            while (m_residentBytes > budget && evictOne(kInvalidIndex)) {}
            while (m_residentBytes > budget && evictFinest()) {}  // T15.5: not even what is in view fits
            trimPool();
            if (!m_tileSets.empty()) updateTiles(frameSlot);
            drainIo();
            issueIo();
        }
        submitCopies();

        m_residency.resize((std::max<usize>)(m_textures.size(), 1));
        u64 wantedBytes = 0, fullBytes = 0;
        u32 streamed = 0;
        for (u32 i = 0; i < m_textures.size(); ++i)
        {
            const Texture& t = m_textures[i];
            m_residency[i] = t.resident >= t.mipCount ? -1.0f :
                             t.tileSet != kInvalidIndex && m_tileSets[t.tileSet].active ? -2.0f - static_cast<f32>(t.tileSet) : static_cast<f32>(t.resident);
            if (t.reserved)
            {
                ++streamed;
                for (u32 m = 0; m <= t.tailMip && m < t.mipCount; ++m)
                {
                    const u64 b = mipBytes(t, m);
                    fullBytes += b;
                    if (m >= t.wanted) wantedBytes += b;
                }
            }
            else
            {
                fullBytes += t.residentBytes;
                wantedBytes += t.residentBytes;
            }
        }
        if (m_textures.empty()) m_residency[0] = -1.0f;
        m_residencySrv = m_device.uploadFrameStructured(m_residency.data(), static_cast<u32>(m_residency.size()));

        m_stats.textures        = static_cast<u32>(m_textures.size());
        m_stats.streamed        = streamed;
        m_stats.ioInFlight      = m_ioInFlight;
        m_stats.uploadsInFlight = static_cast<u32>(m_uploads.size());
        m_stats.residentBytes   = m_residentBytes;
        m_stats.peakResidentBytes = (std::max)(m_stats.peakResidentBytes, m_residentBytes + m_evictingBytes);
        m_stats.wantedBytes     = wantedBytes + static_cast<u64>(m_stats.tilesWanted) * kTileBytes;
        m_wantedBytes           = m_stats.wantedBytes;
        reportMemory();
        m_stats.fullBytes       = fullBytes;
        m_stats.poolBytes       = m_poolTiles * kTileBytes;
        m_stats.budgetBytes     = budgetBytes();
    }

    i32 TextureStreamer::residentMip(u32 slot) const noexcept
    {
        if (slot >= m_textures.size()) return -1;
        const Texture& t = m_textures[slot];
        if (t.tileSet != kInvalidIndex && m_tileSets[t.tileSet].active && t.resident < t.mipCount)
        {
            const std::vector<u8>& c = m_tileSets[t.tileSet].clamp;  // everywhere resident down to this mip
            return c.empty() ? static_cast<i32>(t.tailMip) : *std::max_element(c.begin(), c.end());
        }
        return t.resident < t.mipCount ? static_cast<i32>(t.resident) : -1;
    }
}
