#pragma once

#include <Acheron/Content/AsyncFileReader.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <algorithm>
#include <array>
#include <deque>
#include <filesystem>
#include <string>
#include <vector>

namespace acheron::content
{
    struct StreamingSettings
    {
        bool streaming{ true };        // feedback-driven residency (off: every texture wants full detail)
        u32 budgetMB{ 1024 };          // VRAM for streamed texture mips (packed mip tails always stay)
        u32 uploadMBPerFrame{ 48 };    // copy-queue upload limit per frame
        i32 mipBias{ 0 };              // > 0 requests coarser mips
        u32 keepFrames{ 90 };          // a finer mip stays wanted this many frames after its last request
        bool tiles{ true };            // T10.7: very large textures stream single 64 KiB tiles instead of whole mips
    };

    struct StreamingStats
    {
        u32 textures{ 0 }, streamed{ 0 };
        u32 ioInFlight{ 0 }, uploadsInFlight{ 0 }, budgetLimited{ 0 };
        u64 residentBytes{ 0 }, wantedBytes{ 0 }, fullBytes{ 0 }, poolBytes{ 0 }, budgetBytes{ 0 };
        u64 mipsLoaded{ 0 }, mipsEvicted{ 0 }, bytesUploaded{ 0 };
        u64 lastActivityFrame{ 0 };    // last frame a mip or tile finished loading or was evicted
        u64 peakResidentBytes{ 0 };    // tiles still being unmapped included
        // T10.7: textures that stream tiles
        u32 tiledTextures{ 0 }, tiles{ 0 }, tilesResident{ 0 };
        u32 tilesWanted{ 0 };          // named by the latest feedback, coarser tiles above them included
        u32 tilesMissing{ 0 };         // of those, not resident yet
        u32 tilesInFlight{ 0 };
        u64 tilesLoaded{ 0 }, tilesEvicted{ 0 };
        f32 tileCpuMs{ 0.0f }, tileCpuMaxMs{ 0.0f };  // CPU time per frame: average, worst
        LatencyHistogram tileLatency;  // T15.2: from the first frame that asks for a tile until it can be sampled
    };

    // ---------------------------------------------------------------------------------
    // TextureStreamer — GPU-feedback-driven mip streaming on reserved (tiled) resources.
    //
    //  * Every cooked texture becomes a reserved resource with its full mip chain. Only
    //    the packed mip tail is mapped up front; finer mips are mapped tile by tile into
    //    64 MiB heaps from a shared pool when they are needed and unmapped when not.
    //  * Shading writes the mip each visible texture needs into a feedback buffer (one
    //    atomic per wave per texture, on a rotating 1/4 of the pixels). The buffer is read
    //    back a few frames later and turned into a wanted mip per texture with hysteresis.
    //  * Mips load coarse to fine on the shared IO thread (AsyncFileReader), are copied on the COPY queue
    //    from a private staging ring, and only become visible (through a per-texture LOD
    //    clamp the shaders apply) once their copy has completed — rendering never waits.
    //  * A VRAM budget is enforced by evicting the finest mips that are no longer wanted,
    //    least recently requested first. Eviction raises the clamp first and unmaps the
    //    tiles once every frame that could still sample them has finished.
    //  * T10.7, very large textures (cooked as tiles, see wantsTiledLayout): the same tail stays resident, but every
    //    finer 64 KiB tile streams on its own. Feedback is one entry per mip-0 tile ("cell") holding the finest mip
    //    seen there; the clamp is one byte per cell. A tile wants every coarser tile above it, so the clamp of a cell
    //    says that it is resident down to that mip. Shaders look the clamp up over the whole filter footprint.
    //    TextureTiles.cpp.
    // ---------------------------------------------------------------------------------
    class TextureStreamer : NonCopyable
    {
    public:
        static constexpr u32 kMaxTextures  = 4096;
        static constexpr u32 kMaxTileCells = 65536;  // of all tiled textures (2048-4096 for a 16k one)

        TextureStreamer(gfx::GfxDevice& device, AsyncFileReader& io);
        ~TextureStreamer();

        // Registers a cooked texture file. Returns a slot, or kInvalidIndex on failure.
        u32 add(const std::filesystem::path& cookedFile, const std::string& name, u64 base = 0, u64 length = 0);
        bool writePakTexture(u32 slot, std::ostream& out) const;

        [[nodiscard]] u32 srv(u32 slot) const noexcept { return slot < m_textures.size() ? m_textures[slot].srv : kInvalidIndex; }
        [[nodiscard]] u32 width(u32 slot) const noexcept { return slot < m_textures.size() ? m_textures[slot].header.width : 0; }
        [[nodiscard]] u32 height(u32 slot) const noexcept { return slot < m_textures.size() ? m_textures[slot].header.height : 0; }
        [[nodiscard]] i32 residentMip(u32 slot) const noexcept;  // -1 while nothing is resident
        // Keeps `mip` and coarser wanted without feedback (T10.6 impostor bakes); kCookedMaxMips releases it.
        void pinMip(u32 slot, u32 mip) noexcept { if (slot < m_textures.size()) m_textures[slot].pinned = mip; }
        [[nodiscard]] u32 slotCount() const noexcept { return static_cast<u32>(m_textures.size()); }

        // Once per frame, after GfxDevice::beginFrame and before the frame's GPU work is
        // recorded: consumes feedback, finishes uploads, evicts, issues IO and copies.
        void update();

        // Valid after update(): StructuredBuffer<float> per slot = LOD clamp (-1 = not resident).
        [[nodiscard]] u32 residencySrv() const noexcept { return m_residencySrv; }
        // Valid after update(): StructuredBuffer<uint>, 8 words per tiled texture (see TextureStreaming.hlsli), then the clamps.
        [[nodiscard]] u32 tileTableSrv() const noexcept { return m_tileTableSrv; }
        // Raw u32 per slot (then per cell), cleared and written by the renderer, then copied to the readback.
        [[nodiscard]] u32 feedbackWords() const noexcept { return m_cells > 0 ? kMaxTextures + m_cells : slotCount(); }
        [[nodiscard]] gfx::BufferHandle feedbackBuffer() const noexcept { return m_feedback; }
        [[nodiscard]] gfx::BufferHandle feedbackReadback(u32 frameSlot) const noexcept { return m_feedbackReadback[frameSlot]; }
        void markFeedbackWritten(u32 frameSlot) noexcept { m_feedbackPending[frameSlot] = true; m_feedbackCells[frameSlot] = m_cells; }

        [[nodiscard]] StreamingSettings& settings() noexcept { return m_settings; }
        [[nodiscard]] const StreamingStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] bool reservedResources() const noexcept { return m_reserved; }

    private:
        static constexpr u32 kTileBytes    = D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES;  // 64 KiB
        static constexpr u32 kTilesPerHeap = 1024;                                     // 64 MiB heaps
        static constexpr u64 kStagingSize  = 96ull << 20;

        struct TileRef
        {
            u32 heap{ 0 };
            u32 index{ 0 };
        };

        struct Texture
        {
            std::string name;
            std::filesystem::path file;
            CookedTextureHeader header{};
            gfx::ComPtr<ID3D12Resource> resource;
            gfx::TextureHandle handle{};
            u32 srv{ kInvalidIndex };
            bool reserved{ false };
            u32 mipCount{ 0 };
            u32 tailMip{ 0 };      // first packed mip (= NumStandardMips)
            u32 packedTiles{ 0 };
            std::array<D3D12_SUBRESOURCE_TILING, kCookedMaxMips> tiling{};
            std::array<std::vector<TileRef>, kCookedMaxMips> tiles{};
            std::vector<TileRef> packed;
            u32 resident{ 0 };     // finest resident mip; == mipCount while nothing is resident
            u32 wanted{ 0 };
            u32 requested{ kCookedMaxMips };  // from the latest feedback (kCookedMaxMips = not seen)
            u32 pinned{ kCookedMaxMips };     // pinMip
            u32 finest{ 0 };                  // finest mip that fits the staging ring when loaded whole
            u32 tileSet{ kInvalidIndex };     // m_tileSets
            u64 lastFineFrame{ 0 };
            u64 lastSeenFrame{ 0 };
            u64 blockedUntil{ 0 };
            bool ioPending{ false };
            bool uploading{ false };
            u64 residentBytes{ 0 };
        };

        struct Upload
        {
            gfx::SyncPoint sync{};
            u32 slot{ 0 }, mip{ 0 };  // mip == tailMip means the packed tail
        };
        struct Eviction
        {
            u64 frame{ 0 };
            u32 slot{ 0 }, mip{ 0 };
            std::vector<TileRef> tiles;
        };
        // ---- T10.7: tiles --------------------------------------------------------------
        enum class TileState : u8 { Absent, Loading, Uploading, Resident, Evicting };
        struct Tile
        {
            u64 lastWanted{ 0 };
            TileRef ref{};
            TileState state{ TileState::Absent };
            u32 wantedMs{ 0 };  // since when it is asked for (0 = it isn't)
        };
        struct TileLevel
        {
            u32 first{ 0 }, w{ 0 }, h{ 0 };  // tiles
        };
        struct TileSet
        {
            u32 slot{ 0 };
            u32 firstCell{ 0 };
            std::vector<TileLevel> levels;   // one per unpacked mip; level 0 = the cells
            std::vector<Tile> tiles;
            std::vector<u8> clamp;           // per cell: finest mip resident there and all the way up
            bool active{ true };             // false: streams whole mips (settings.tiles off)
            bool dirty{ true };
            u64 blockedUntil{ 0 };
        };
        struct TileKey
        {
            u32 set{ 0 }, tile{ 0 };
        };
        struct TileEviction
        {
            u64 frame{ 0 };
            TileKey key{};
        };
        struct TileMapping
        {
            u32 set{ 0 }, tile{ 0 }, heap{ 0 }, index{ 0 };
        };
        static constexpr u32 kTileUpload       = 0x80000000u;  // Upload::mip: tile index of a tiled texture
        static constexpr u32 kMaxTilesInFlight = 192;
        static constexpr u32 kMaxTileUploads   = 128;          // per frame (8 MiB)

        void addTileSet(u32 slot);
        [[nodiscard]] u32 levelOf(const TileSet& s, u32 tile) const;
        void wantTile(u32 set, u32 mip, u32 x, u32 y);
        void updateTileMode(TileSet& s);
        void updateTiles(u32 frameSlot);
        void consumeTileFeedback(u32 frameSlot);
        void issueTileIo();
        void drainTileIo();
        // Evicts up to `count` tiles, least recently wanted first and children before parents. Tiles wanted within the
        // keep time go only if `finerThan` > 0, and only those of finer mips than that, finest first.
        u32 evictTiles(u32 count, u32 finerThan);
        void processTileEvictions();
        void applyMappings(std::vector<TileMapping>& list, bool map);
        void buildClamp(TileSet& s);
        [[nodiscard]] u64 tileKeepFrames() const { return (std::min)(m_settings.keepFrames, 30u); }

        struct StagingInFlight
        {
            gfx::SyncPoint sync{};
            u64 end{ 0 };
        };

        [[nodiscard]] u64 mipBytes(const Texture& t, u32 mip) const;
        bool allocateTiles(u32 count, std::vector<TileRef>& out);
        void freeTiles(const std::vector<TileRef>& tiles);
        void mapTiles(Texture& t, u32 subresource, bool packed, const std::vector<TileRef>& tiles);
        void unmapTiles(Texture& t, u32 subresource, bool packed, const std::vector<TileRef>& tiles);
        u64 allocateStaging(u64 size);  // returns ring offset or ~0ull
        void reclaimStaging();
        // Copies mips [firstMip, firstMip + count) from `data` (cooked layout, contiguous).
        bool recordCopy(Texture& t, u32 firstMip, u32 count, const u8* data);
        void submitCopies();
        void completeUploads();
        void consumeFeedback(u32 frameSlot);
        void updateWanted();
        void processEvictions(bool force);
        bool evictOne(u32 exceptSlot);
        bool evictFinest();                       // T15.5: the largest mip in the pool, wanted or not
        void evictTile(u32 set, u32 tile);
        // T15.5: bytes the resident mips may use: the setting, or less when the pool's share of the video memory is smaller.
        [[nodiscard]] u64 budgetBytes() const;
        [[nodiscard]] u64 maxPoolHeaps() const;
        void reportMemory();
        void trimPool();                          // releases tile heaps the pool no longer needs
        void evictMip(u32 slot);
        void issueIo();
        void drainIo();
        void loadTailSync(u32 slot);

        gfx::GfxDevice& m_device;
        bool m_reserved{ false };
        StreamingSettings m_settings{};
        StreamingStats m_stats{};
        std::vector<Texture> m_textures;
        u64 m_frame{ 0 };

        std::vector<gfx::ComPtr<ID3D12Heap>> m_heaps;
        std::vector<std::vector<u32>> m_freeTiles;
        u64 m_poolTiles{ 0 }, m_usedTiles{ 0 };
        u32 m_vramPool{ kInvalidIndex };
        u32 m_drain{ kInvalidIndex };             // heap being emptied: gets no new tiles
        u64 m_emptySince{ 0 };
        u64 m_wantedBytes{ 0 };

        gfx::ComPtr<ID3D12Resource> m_staging;
        u8* m_stagingCpu{ nullptr };
        u64 m_stagingWrite{ 0 }, m_stagingRead{ 0 };
        std::deque<StagingInFlight> m_stagingInFlight;
        gfx::CommandList* m_copyList{ nullptr };
        std::vector<Upload> m_recorded;
        std::deque<Upload> m_uploads;
        std::deque<Eviction> m_evictions;
        u64 m_residentBytes{ 0 };

        std::vector<TileSet> m_tileSets;
        u32 m_cells{ 0 };
        std::vector<TileKey> m_tileWants;          // missing tiles of the latest feedback
        std::deque<TileEviction> m_tileEvictions;
        std::vector<TileMapping> m_tileMappings;   // scratch
        u64 m_evictingBytes{ 0 };                  // tiles out of use, memory not free yet
        u32 m_tilesLoading{ 0 };
        std::array<u32, gfx::kMaxFramesInFlight> m_feedbackCells{};
        std::vector<u32> m_tileTable;
        u32 m_tileTableSrv{ kInvalidIndex };
        u32 m_tileChannel{ 0 };

        gfx::BufferHandle m_feedback{};
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_feedbackReadback{};
        std::array<bool, gfx::kMaxFramesInFlight> m_feedbackPending{};
        bool m_feedbackThisFrame{ false };
        u32 m_residencySrv{ kInvalidIndex };
        std::vector<f32> m_residency;

        AsyncFileReader& m_io;
        u32 m_ioChannel{ 0 };
        u32 m_nowMs{ 0 };
        u32 m_ioInFlight{ 0 };
        u64 m_ioBytesInFlight{ 0 };
    };
}
