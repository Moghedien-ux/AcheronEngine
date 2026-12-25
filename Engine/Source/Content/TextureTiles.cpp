// T10.7: per-tile residency of very large textures (the rest of the class is in TextureStreamer.cpp).
#include <Acheron/Content/TextureStreamer.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <chrono>
#include <cstring>

namespace acheron::content
{
    using namespace gfx;

    void TextureStreamer::addTileSet(u32 slot)
    {
        Texture& t = m_textures[slot];
        u32 tiledMips = 0;
        while (tiledMips < t.mipCount && t.header.mips[tiledMips].tiled) ++tiledMips;
        if (tiledMips == 0) return;

        TileSet s{};
        s.slot      = slot;
        s.firstCell = m_cells;
        u32 tiles = 0;
        bool ok = t.tailMip > 0 && t.tailMip <= tiledMips;  // every mip above the driver's packed tail is stored as tiles
        const TextureTileShape shape = textureTileShape(t.header.blockBytes, t.header.blockDim);
        for (u32 m = 0; m < t.tailMip && ok; ++m)
        {
            const TileLevel l{ tiles, t.tiling[m].WidthInTiles, t.tiling[m].HeightInTiles };
            ok = l.w == t.header.mips[m].width / shape.width && l.h == t.header.mips[m].height / shape.height;
            s.levels.push_back(l);
            tiles += l.w * l.h;
        }
        const u32 cells = s.levels.empty() ? 0 : s.levels[0].w * s.levels[0].h;
        if (!ok || m_cells + cells > kMaxTileCells)
        {
            ACH_LOG_WARN("Streaming", "'{}' streams whole mips: {}.", t.name, ok ? "too many tiled textures" : "unexpected tile layout");
            return;
        }
        s.tiles.resize(tiles);
        s.clamp.assign(cells, static_cast<u8>(t.tailMip));
        m_cells += cells;
        t.tileSet = static_cast<u32>(m_tileSets.size());
        m_tileSets.push_back(std::move(s));
    }

    u32 TextureStreamer::levelOf(const TileSet& s, u32 tile) const
    {
        u32 m = 0;
        while (m + 1 < s.levels.size() && tile >= s.levels[m + 1].first) ++m;
        return m;
    }

    // =================================================================================
    // Feedback
    // =================================================================================
    // Wants the tile and the coarser ones above it. x, y are in tiles of `mip`.
    void TextureStreamer::wantTile(u32 set, u32 mip, u32 x, u32 y)
    {
        TileSet& s = m_tileSets[set];
        for (u32 m = mip; m < s.levels.size(); ++m, x >>= 1, y >>= 1)
        {
            const TileLevel& l = s.levels[m];
            const u32 i = l.first + y * l.w + x;
            Tile& t = s.tiles[i];
            if (t.lastWanted == m_frame) return;  // so are the ones above
            if (t.state != TileState::Resident && (t.wantedMs == 0 || m_frame - t.lastWanted > 30)) t.wantedMs = m_nowMs;
            t.lastWanted = m_frame;
            ++m_stats.tilesWanted;
            if (t.state != TileState::Resident) ++m_stats.tilesMissing;
            if (t.state == TileState::Absent && m_frame >= s.blockedUntil) m_tileWants.push_back({ set, i });
        }
    }

    void TextureStreamer::consumeTileFeedback(u32 frameSlot)
    {
        const u32* words = nullptr;
        if (m_feedbackThisFrame)
        {
            const Buffer& rb = m_device.get(m_feedbackReadback[frameSlot]);
            words = reinterpret_cast<const u32*>(rb.mapped) + kMaxTextures;
        }
        const bool counted = words || !m_settings.streaming;
        if (counted) m_stats.tilesWanted = m_stats.tilesMissing = 0;
        m_tileWants.clear();
        for (u32 i = 0; i < m_tileSets.size(); ++i)
        {
            TileSet& s = m_tileSets[i];
            const Texture& t = m_textures[s.slot];
            if (!s.active || !m_settings.tiles || t.resident >= t.mipCount) continue;
            const u32 levels = static_cast<u32>(s.levels.size());
            const u32 all = m_settings.streaming ? t.pinned : 0u;  // this mip and coarser, everywhere
            if (all < levels)
            {
                for (u32 y = 0; y < s.levels[all].h; ++y)
                    for (u32 x = 0; x < s.levels[all].w; ++x) wantTile(i, all, x, y);
            }
            const u32 cells = static_cast<u32>(s.clamp.size()), w = s.levels[0].w;
            if (!words || !m_settings.streaming || s.firstCell + cells > m_feedbackCells[frameSlot]) continue;
            for (u32 c = 0; c < cells; ++c)
            {
                const u32 v = words[s.firstCell + c];
                if (v == 0 || v > kCookedMaxMips) continue;
                const u32 mip = static_cast<u32>((std::max)(static_cast<i32>(kCookedMaxMips - v) + m_settings.mipBias, 0));
                if (mip < levels) wantTile(i, mip, (c % w) >> mip, (c / w) >> mip);
            }
        }
        // Coarse first: every tile that arrives sharpens the largest area it can.
        std::sort(m_tileWants.begin(), m_tileWants.end(), [&](const TileKey& a, const TileKey& b) {
            const u32 la = levelOf(m_tileSets[a.set], a.tile), lb = levelOf(m_tileSets[b.set], b.tile);
            if (la != lb) return la > lb;
            return a.set != b.set ? a.set < b.set : a.tile < b.tile;  // file order
        });
    }

    // =================================================================================
    // Eviction
    // =================================================================================
    u32 TextureStreamer::evictTiles(u32 count, u32 finerThan)
    {
        struct Candidate { u64 age; u32 set, tile, mip; };
        std::vector<Candidate> list;
        for (u32 i = 0; i < m_tileSets.size(); ++i)
        {
            const TileSet& s = m_tileSets[i];
            for (u32 m = 0; m < s.levels.size(); ++m)
            {
                const TileLevel& l = s.levels[m];
                for (u32 k = l.first; k < l.first + l.w * l.h; ++k)
                {
                    const Tile& t = s.tiles[k];
                    if (t.state != TileState::Resident) continue;
                    if (s.active && m_frame - t.lastWanted <= tileKeepFrames() && m >= finerThan) continue;
                    list.push_back({ t.lastWanted, i, k, m });
                }
            }
        }
        // A tile was wanted whenever one of its children was, so this order takes children first.
        std::sort(list.begin(), list.end(), [&](const Candidate& a, const Candidate& b) {
            if (finerThan > 0 && a.mip != b.mip) return a.mip < b.mip;
            if (a.age != b.age) return a.age < b.age;
            return a.mip < b.mip;
        });
        u32 done = 0;
        for (const Candidate& c : list)
        {
            if (done == count) break;
            TileSet& s = m_tileSets[c.set];
            const TileLevel& l = s.levels[c.mip];
            bool children = false;
            if (c.mip > 0)
            {
                const TileLevel& f = s.levels[c.mip - 1];
                const u32 x = (c.tile - l.first) % l.w * 2, y = (c.tile - l.first) / l.w * 2;
                for (u32 cy = y; cy < (std::min)(y + 2, f.h); ++cy)
                    for (u32 cx = x; cx < (std::min)(x + 2, f.w); ++cx)
                    {
                        const TileState st = s.tiles[f.first + cy * f.w + cx].state;
                        children |= st != TileState::Absent && st != TileState::Evicting;
                    }
            }
            if (children) continue;
            evictTile(c.set, c.tile);
            ++done;
        }
        return done;
    }

    void TextureStreamer::evictTile(u32 set, u32 tile)
    {
        TileSet& s = m_tileSets[set];
        s.tiles[tile].state = TileState::Evicting;
        s.dirty = true;
        m_tileEvictions.push_back({ m_frame, { set, tile } });
        m_residentBytes -= kTileBytes;
        m_evictingBytes += kTileBytes;
        m_textures[s.slot].residentBytes -= kTileBytes;
        ++m_stats.tilesEvicted;
        m_stats.lastActivityFrame = m_frame;
    }

    void TextureStreamer::processTileEvictions()
    {
        m_tileMappings.clear();
        // Frames recorded before the clamp was raised must have finished on the GPU.
        while (!m_tileEvictions.empty() && m_frame >= m_tileEvictions.front().frame + kMaxFramesInFlight + 1)
        {
            const TileKey k = m_tileEvictions.front().key;
            m_tileEvictions.pop_front();
            Tile& t = m_tileSets[k.set].tiles[k.tile];
            m_tileMappings.push_back({ k.set, k.tile, 0, 0 });
            m_freeTiles[t.ref.heap].push_back(t.ref.index);
            m_usedTiles -= (std::min<u64>)(m_usedTiles, 1);
            m_evictingBytes -= kTileBytes;
            t.state = TileState::Absent;
        }
        applyMappings(m_tileMappings, false);
    }

    // One UpdateTileMappings call per texture and heap: the calls are what costs, not the tiles in them.
    void TextureStreamer::applyMappings(std::vector<TileMapping>& list, bool map)
    {
        if (list.empty()) return;
        std::sort(list.begin(), list.end(), [](const TileMapping& a, const TileMapping& b) { return a.set != b.set ? a.set < b.set : a.heap != b.heap ? a.heap < b.heap : a.tile < b.tile; });
        std::vector<D3D12_TILED_RESOURCE_COORDINATE> coords;
        std::vector<D3D12_TILE_REGION_SIZE> sizes(list.size(), D3D12_TILE_REGION_SIZE{ 1, FALSE, 1, 1, 1 });
        std::vector<UINT> offsets, counts(list.size(), 1u);
        std::vector<D3D12_TILE_RANGE_FLAGS> flags(list.size(), D3D12_TILE_RANGE_FLAG_NONE);
        ID3D12CommandQueue* q = m_device.copyQueue().native();
        for (usize b = 0; b < list.size();)
        {
            usize e = b;
            coords.clear();
            offsets.clear();
            const TileSet& s = m_tileSets[list[b].set];
            for (; e < list.size() && list[e].set == list[b].set && list[e].heap == list[b].heap; ++e)
            {
                const u32 m = levelOf(s, list[e].tile), i = list[e].tile - s.levels[m].first;
                coords.push_back({ i % s.levels[m].w, i / s.levels[m].w, 0, m });
                offsets.push_back(list[e].index);
            }
            const UINT n = static_cast<UINT>(e - b);
            ID3D12Resource* res = m_textures[s.slot].resource.Get();
            if (map)
            {
                q->UpdateTileMappings(res, n, coords.data(), sizes.data(), m_heaps[list[b].heap].Get(), n, flags.data(), offsets.data(), counts.data(), D3D12_TILE_MAPPING_FLAG_NONE);
            }
            else
            {
                const D3D12_TILE_RANGE_FLAGS none = D3D12_TILE_RANGE_FLAG_NULL;
                const UINT zero = 0;
                q->UpdateTileMappings(res, n, coords.data(), sizes.data(), nullptr, 1, &none, &zero, &n, D3D12_TILE_MAPPING_FLAG_NONE);
            }
            b = e;
        }
    }

    // =================================================================================
    // IO
    // =================================================================================
    void TextureStreamer::drainTileIo()
    {
        m_tileMappings.clear();
        std::vector<TileRef> ref;
        for (u32 n = 0; n < kMaxTileUploads;)
        {
            AsyncFileReader::Result res;
            if (!m_io.poll(m_tileChannel, res)) break;
            const u32 set = static_cast<u32>(res.user >> 32), tile = static_cast<u32>(res.user);
            TileSet& s = m_tileSets[set];
            Tile& t = s.tiles[tile];
            Texture& tex = m_textures[s.slot];
            const auto drop = [&] {
                t.state = TileState::Absent;
                --m_tilesLoading;
            };
            if (!res.ok)
            {
                ACH_LOG_WARN("Streaming", "Read failed: '{}' tile {}.", tex.file.string(), tile);
                s.blockedUntil = m_frame + 600;
                drop();
                continue;
            }
            if (!s.active || m_frame - t.lastWanted > tileKeepFrames() || !allocateTiles(1, ref))  // out of view meanwhile, or the pool is full
            {
                drop();
                continue;
            }
            const u64 staging = allocateStaging(kTileBytes);
            if (staging == ~0ull)
            {
                freeTiles(ref);
                m_io.putBack(m_tileChannel, std::move(res));
                break;
            }
            --m_tilesLoading;
            t.state = TileState::Uploading;
            t.ref   = ref[0];
            m_tileMappings.push_back({ set, tile, t.ref.heap, t.ref.index });
            m_residentBytes   += kTileBytes;
            tex.residentBytes += kTileBytes;

            // A tile is stored the way a copy reads it: rows of blocks, 512 or 1024 bytes each.
            std::memcpy(m_stagingCpu + staging, res.data.data(), kTileBytes);
            if (!m_copyList) m_copyList = m_device.copyQueue().acquireList();
            const TextureTileShape shape = textureTileShape(tex.header.blockBytes, tex.header.blockDim);
            const u32 m = levelOf(s, tile), i = tile - s.levels[m].first;
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource        = tex.resource.Get();
            dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.SubresourceIndex = m;
            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource                          = m_staging.Get();
            src.Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src.PlacedFootprint.Offset             = staging;
            src.PlacedFootprint.Footprint.Format   = static_cast<DXGI_FORMAT>(tex.header.format);
            src.PlacedFootprint.Footprint.Width    = shape.width;
            src.PlacedFootprint.Footprint.Height   = shape.height;
            src.PlacedFootprint.Footprint.Depth    = 1;
            src.PlacedFootprint.Footprint.RowPitch = shape.width / tex.header.blockDim * tex.header.blockBytes;
            m_copyList->native()->CopyTextureRegion(&dst, i % s.levels[m].w * shape.width, i / s.levels[m].w * shape.height, 0, &src, nullptr);
            m_recorded.push_back({ {}, s.slot, kTileUpload | tile });
            m_stats.bytesUploaded += kTileBytes;
            ++n;
        }
        applyMappings(m_tileMappings, true);  // before the copies: they are submitted at the end of update()
    }

    void TextureStreamer::issueTileIo()
    {
        const u64 budget = budgetBytes();
        const auto used = [&] { return m_residentBytes + m_evictingBytes + m_ioBytesInFlight + static_cast<u64>(m_tilesLoading) * kTileBytes; };
        // Memory comes back a few frames after an eviction, so keep some free while tiles are asked for.
        const u64 reserve = (std::min<u64>)(4ull << 20, budget / 8);
        const u64 need = (std::min<u64>)(m_tileWants.size(), kMaxTilesInFlight) * kTileBytes;
        if (need > 0 && used() - m_evictingBytes + need + reserve > budget)
        {
            const u32 count = static_cast<u32>((used() - m_evictingBytes + need + reserve - budget + kTileBytes - 1) / kTileBytes);
            u32 freed = evictTiles(count, 0);
            // Everything is in use: a coarse tile is worth more than a fine one.
            if (freed == 0 && used() + kTileBytes > budget)
            {
                const u32 mip = levelOf(m_tileSets[m_tileWants[0].set], m_tileWants[0].tile);
                if (mip > 0) freed = evictTiles((std::min)(count, 16u), mip);
            }
        }
        u32 limited = 0;
        for (const TileKey& k : m_tileWants)
        {
            if (m_tilesLoading >= kMaxTilesInFlight) break;
            if (used() + kTileBytes > budget)
            {
                ++limited;
                continue;
            }
            TileSet& s = m_tileSets[k.set];
            const Texture& t = m_textures[s.slot];
            const u32 m = levelOf(s, k.tile);
            s.tiles[k.tile].state = TileState::Loading;
            ++m_tilesLoading;
            m_io.request(m_tileChannel, (static_cast<u64>(k.set) << 32) | k.tile, t.file,
                         t.header.mips[m].offset + static_cast<u64>(k.tile - s.levels[m].first) * kTextureTileBytes, kTextureTileBytes);
        }
        m_stats.budgetLimited += limited;
    }

    // =================================================================================
    // Per frame
    // =================================================================================
    // Moves a texture between tiles and whole mips once nothing of the other kind is left.
    void TextureStreamer::updateTileMode(TileSet& s)
    {
        if (s.active == m_settings.tiles) return;
        Texture& t = m_textures[s.slot];
        if (s.active)
        {
            if (std::all_of(s.tiles.begin(), s.tiles.end(), [](const Tile& i) { return i.state == TileState::Absent; }))
            {
                s.active = false;
                return;
            }
            for (Tile& i : s.tiles) i.lastWanted = 0;
            evictTiles(~0u, 0);  // once per frame until the ones still loading are gone too
        }
        else
        {
            t.wanted = t.tailMip;
            while (t.resident < t.tailMip && !t.uploading) evictMip(s.slot);
            const bool evicting = std::any_of(m_evictions.begin(), m_evictions.end(), [&](const Eviction& e) { return e.slot == s.slot; });
            if (t.resident == t.tailMip && !t.uploading && !t.ioPending && !evicting) s.active = true;
        }
    }

    // Clamp per cell: walks from the coarsest level down while the tiles are resident.
    void TextureStreamer::buildClamp(TileSet& s)
    {
        const u32 levels = static_cast<u32>(s.levels.size());
        std::vector<u8> above, cur;
        for (u32 m = levels; m-- > 0;)
        {
            const TileLevel& l = s.levels[m];
            cur.assign(static_cast<usize>(l.w) * l.h, static_cast<u8>(levels));
            for (u32 y = 0; y < l.h; ++y)
                for (u32 x = 0; x < l.w; ++x)
                {
                    const u32 i = y * l.w + x;
                    const u8 up = m + 1 < levels ? above[(y >> 1) * s.levels[m + 1].w + (x >> 1)] : static_cast<u8>(levels);
                    cur[i] = up == m + 1 && s.tiles[l.first + i].state == TileState::Resident ? static_cast<u8>(m) : up;
                }
            above.swap(cur);
        }
        s.clamp = std::move(above);
        s.dirty = false;
    }

    void TextureStreamer::updateTiles(u32 frameSlot)
    {
        const auto t0 = std::chrono::steady_clock::now();
        processTileEvictions();
        for (TileSet& s : m_tileSets) updateTileMode(s);
        consumeTileFeedback(frameSlot);
        const u64 budget = budgetBytes();
        if (m_residentBytes > budget)  // budget lowered: tiles in view go as well, finest first
            evictTiles(static_cast<u32>((m_residentBytes - budget + kTileBytes - 1) / kTileBytes), kCookedMaxMips);
        drainTileIo();
        issueTileIo();

        constexpr u32 kRecord = 8;
        m_tileTable.assign(m_tileSets.size() * kRecord, 0u);
        m_stats.tiledTextures = m_stats.tiles = m_stats.tilesResident = 0;
        for (u32 i = 0; i < m_tileSets.size(); ++i)
        {
            TileSet& s = m_tileSets[i];
            if (s.dirty) buildClamp(s);
            const Texture& t = m_textures[s.slot];
            const u32 first = static_cast<u32>(m_tileTable.size());
            m_tileTable.resize(first + (s.clamp.size() + 3) / 4, 0u);
            std::memcpy(&m_tileTable[first], s.clamp.data(), s.clamp.size());
            const u32 r[kRecord] = { kMaxTextures + s.firstCell, first, s.levels[0].w, s.levels[0].h, static_cast<u32>(s.levels.size()), t.header.width, t.header.height, 0u };
            std::memcpy(&m_tileTable[static_cast<usize>(i) * kRecord], r, sizeof(r));
            if (!s.active) continue;
            ++m_stats.tiledTextures;
            m_stats.tiles += static_cast<u32>(s.tiles.size());
            m_stats.tilesResident += static_cast<u32>(std::count_if(s.tiles.begin(), s.tiles.end(), [](const Tile& k) { return k.state == TileState::Resident; }));
        }
        m_stats.tilesInFlight = m_tilesLoading;
        m_tileTableSrv = m_device.uploadFrameStructured(m_tileTable.data(), static_cast<u32>(m_tileTable.size()));
        const f32 ms = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_stats.tileCpuMs    = m_stats.tileCpuMs == 0.0f ? ms : m_stats.tileCpuMs + (ms - m_stats.tileCpuMs) * 0.01f;
        m_stats.tileCpuMaxMs = (std::max)(m_stats.tileCpuMaxMs, ms);
    }
}
