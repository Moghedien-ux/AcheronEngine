#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <unordered_set>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace acheron::content
{
    namespace
    {
        constexpr u32 kWorldMagic = 0x4E525441u;  // "ATRN"
        constexpr u32 kEditMagic  = 0x45525441u;  // "ATRE"
        constexpr u32 kVersion    = 1;            // file format and the way coarser levels are built
        constexpr usize kSamples      = usize{ kTerrainSide } * kTerrainSide;
        constexpr usize kSplatSamples = usize{ kTerrainSplatSide } * kTerrainSplatSide;
        constexpr usize kPatches      = usize{ kTerrainPatches } * kTerrainPatches;

        struct WorldHeader
        {
            u32 magic, version;
            u64 key;
            u64 indexOffset;
            u32 tilesPerSide, tileCount;
        };
        static_assert(sizeof(WorldHeader) == 32);

        struct EditHeader { u32 magic, version; u64 key; u32 count, pad; };
        struct EditRecord { u64 key; u32 size, holes; };  // T26.10: holes != 0: the tile has some

        [[nodiscard]] i32 floorDiv(i32 a, i32 b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

        // ---- Rice codes ----------------------------------------------------------------
        [[nodiscard]] u32 zigzag(i32 v) { return (static_cast<u32>(v) << 1) ^ static_cast<u32>(v >> 31); }
        [[nodiscard]] i32 unzigzag(u32 v) { return static_cast<i32>(v >> 1) ^ -static_cast<i32>(v & 1u); }

        constexpr u32 kEscape = 24;  // this many ones: the value follows in 32 bits

        class BitWriter
        {
        public:
            explicit BitWriter(std::vector<u8>& out) : m_out(out) {}
            void put(u32 value, u32 bits)
            {
                m_acc = (m_acc << bits) | (bits == 32 ? value : value & ((1u << bits) - 1u));
                m_count += bits;
                while (m_count >= 8) { m_count -= 8; m_out.push_back(static_cast<u8>(m_acc >> m_count)); }
            }
            void rice(u32 v, u32 k)
            {
                const u32 q = v >> k;
                if (q >= kEscape) { put((1u << kEscape) - 1u, kEscape); put(v, 32); return; }
                put((1u << (q + 1)) - 2u, q + 1);
                if (k) put(v, k);
            }
            void flush() { if (m_count) put(0, 8 - m_count); }
        private:
            std::vector<u8>& m_out;
            u64 m_acc{ 0 };
            u32 m_count{ 0 };
        };

        class BitReader
        {
        public:
            BitReader(const u8* p, const u8* end) : m_p(p), m_end(end) {}
            [[nodiscard]] u32 get(u32 bits)
            {
                if (bits == 0) return 0;
                fill();
                const u32 v = static_cast<u32>(m_acc >> (64 - bits));
                m_acc <<= bits;
                m_count -= static_cast<i32>(bits);
                return v;
            }
            [[nodiscard]] u32 rice(u32 k)
            {
                fill();
                const u32 q = static_cast<u32>(std::countl_one(m_acc));
                if (q >= kEscape) { m_acc <<= kEscape; m_count -= kEscape; return get(32); }
                m_acc <<= q + 1;
                m_count -= static_cast<i32>(q + 1);
                return k ? (q << k) | get(k) : q;
            }
            [[nodiscard]] bool failed() const { return m_past > m_count; }  // read past the end of the data
        private:
            void fill()
            {
                for (; m_count <= 56; m_count += 8)
                {
                    if (m_p < m_end) m_acc |= u64{ *m_p++ } << (56 - m_count);
                    else m_past += 8;  // zeros
                }
            }
            const u8* m_p;
            const u8* m_end;
            u64 m_acc{ 0 };
            i32 m_count{ 0 };
            i64 m_past{ 0 };
        };

        [[nodiscard]] u32 riceParameter(const u32* v, usize n)
        {
            u64 sum = 0;
            for (usize i = 0; i < n; ++i) sum += v[i];
            const u64 mean = sum / (std::max<usize>)(n, 1);
            u32 best = mean > 0 ? static_cast<u32>(std::bit_width(mean)) - 1u : 0u;
            u64 bestBits = ~0ull;
            const u32 from = best > 0 ? best - 1 : 0, to = (std::min)(best + 1, 24u);
            for (u32 k = from; k <= to; ++k)
            {
                u64 bits = n * (k + 1);
                for (usize i = 0; i < n; ++i) bits += (std::min)(v[i] >> k, kEscape + 32u);
                if (bits < bestBits) { bestBits = bits; best = k; }
            }
            return best;
        }

        // A 2D field: predicted from the left, upper and upper-left neighbours, one Rice parameter per row.
        template <class Get>
        void writeField(BitWriter& bits, u32 side, Get get)
        {
            std::vector<i32> prev(side, 0), row(side);
            std::vector<u32> code(side);
            for (u32 y = 0; y < side; ++y)
            {
                for (u32 x = 0; x < side; ++x) row[x] = get(y * side + x);
                code[0] = zigzag(row[0] - prev[0]);
                for (u32 x = 1; x < side; ++x) code[x] = zigzag(row[x] - (row[x - 1] + prev[x] - prev[x - 1]));
                const u32 k = riceParameter(code.data(), side);
                bits.put(k, 5);
                for (u32 x = 0; x < side; ++x) bits.rice(code[x], k);
                std::swap(prev, row);
            }
        }
        template <class Set>
        void readField(BitReader& bits, u32 side, Set set)
        {
            std::vector<i32> prev(side, 0), row(side);
            for (u32 y = 0; y < side; ++y)
            {
                const u32 k = bits.get(5);
                i32 left = row[0] = prev[0] + unzigzag(bits.rice(k));
                for (u32 x = 1; x < side; ++x) row[x] = left = unzigzag(bits.rice(k)) + left + prev[x] - prev[x - 1];
                for (u32 x = 0; x < side; ++x) set(y * side + x, row[x]);
                std::swap(prev, row);
            }
        }

        // Height range of a patch from the tile's own samples.
        void ownBounds(const std::vector<i32>& h, u32 px, u32 pz, i32& lo, i32& hi)
        {
            lo = INT32_MAX;
            hi = INT32_MIN;
            for (u32 z = 0; z <= kTerrainPatchQuads; ++z)
            {
                const i32* r = &h[(usize{ pz } * kTerrainPatchQuads + z + 1) * kTerrainSide + px * kTerrainPatchQuads + 1];
                for (u32 x = 0; x <= kTerrainPatchQuads; ++x) { lo = (std::min)(lo, r[x]); hi = (std::max)(hi, r[x]); }
            }
        }

        // ---- coarser levels: [1 2 1] tent at every second sample -------------------------
        struct HeightTent
        {
            template <class At> i32 operator()(At at, i32 x, i32 z) const
            {
                const i32 s = at(x - 1, z - 1) + 2 * at(x, z - 1) + at(x + 1, z - 1) + 2 * (at(x - 1, z) + 2 * at(x, z) + at(x + 1, z)) +
                              at(x - 1, z + 1) + 2 * at(x, z + 1) + at(x + 1, z + 1);
                return (s + 8) >> 4;
            }
        };
        struct SplatTent
        {
            template <class At> u32 operator()(At at, i32 x, i32 z) const
            {
                u32 rb = 0x00080008u, ga = 0x00080008u;
                for (i32 j = -1; j <= 1; ++j)
                    for (i32 i = -1; i <= 1; ++i)
                    {
                        const u32 v = at(x + i, z + j), w = (i == 0 ? 2u : 1u) * (j == 0 ? 2u : 1u);
                        rb += (v & 0x00FF00FFu) * w;
                        ga += ((v >> 8) & 0x00FF00FFu) * w;
                    }
                return ((rb >> 4) & 0x00FF00FFu) | (((ga >> 4) & 0x00FF00FFu) << 8);
            }
        };

        // A rectangle of one level: samples x0 .. x0 + w - 1.
        template <class T>
        struct Block
        {
            i32 x0{ 0 }, z0{ 0 };
            u32 w{ 0 }, h{ 0 };
            std::vector<T> v;
            [[nodiscard]] T at(i32 x, i32 z) const { return v[static_cast<usize>(z - z0) * w + static_cast<usize>(x - x0)]; }
            T& at(i32 x, i32 z) { return v[static_cast<usize>(z - z0) * w + static_cast<usize>(x - x0)]; }
            // Samples outside the world repeat the world's edge.
            void clampOutside(i32 last)
            {
                for (u32 j = 0; j < h; ++j)
                    for (u32 i = 0; i < w; ++i)
                    {
                        const i32 x = x0 + static_cast<i32>(i), z = z0 + static_cast<i32>(j);
                        const i32 cx = std::clamp(x, 0, last), cz = std::clamp(z, 0, last);
                        if (cx != x || cz != z) at(x, z) = at(cx, cz);
                    }
            }
            template <class Tent>
            void downsample(Block& out, i32 ox0, i32 oz0, u32 side, i32 outLast, Tent tent, JobSystem* jobs) const
            {
                out.x0 = ox0; out.z0 = oz0; out.w = out.h = side;
                out.v.resize(usize{ side } * side);
                const auto get = [this](i32 x, i32 z) { return at(x, z); };
                const auto rows = [&](usize b, usize e) {
                    for (usize j = b; j < e; ++j)
                        for (u32 i = 0; i < side; ++i) out.v[j * side + i] = tent(get, (ox0 + static_cast<i32>(i)) * 2, (oz0 + static_cast<i32>(j)) * 2);
                };
                if (jobs) jobs->parallelFor(side, 64, rows); else rows(0, side);
                out.clampOutside(outLast);
            }
        };

        template <class T>
        void cutTile(const Block<T>& b, i32 x0, i32 z0, u32 side, std::vector<T>& out)
        {
            out.resize(usize{ side } * side);
            for (u32 j = 0; j < side; ++j)
                std::memcpy(&out[usize{ j } * side], &b.v[static_cast<usize>(z0 - 1 + static_cast<i32>(j) - b.z0) * b.w + static_cast<usize>(x0 - 1 - b.x0)], side * sizeof(T));
        }
    }

    std::vector<u8> encodeTerrainTile(const TerrainTile& t)
    {
        std::vector<u8> out;
        out.reserve(64 * 1024);
        BitWriter bits(out);
        writeField(bits, kTerrainSide, [&](usize i) { return t.heights[i]; });

        // How far the finer levels leave the tile's own patch ranges.
        std::vector<u32> extra(kPatches * 2);
        for (u32 pz = 0; pz < kTerrainPatches; ++pz)
            for (u32 px = 0; px < kTerrainPatches; ++px)
            {
                i32 lo, hi;
                ownBounds(t.heights, px, pz, lo, hi);
                const usize i = (usize{ pz } * kTerrainPatches + px) * 2;
                extra[i]     = static_cast<u32>((std::max)(lo - t.bounds[i], 0));
                extra[i + 1] = static_cast<u32>((std::max)(t.bounds[i + 1] - hi, 0));
            }
        const u32 k = riceParameter(extra.data(), extra.size());
        bits.put(k, 5);
        for (const u32 e : extra) bits.rice(e, k);

        // Three layers (grass is the rest of 255). The generator only uses multiples of 8; painted tiles keep every step.
        u32 low = 0, sums = 1;
        for (const u32 s : t.splat)
        {
            low |= s >> 8;
            if (((s & 255u) + ((s >> 8) & 255u) + ((s >> 16) & 255u) + (s >> 24)) != 255u) sums = 0;
        }
        const u32 shift = (low & 0x070707u) == 0u ? 3u : 0u;
        bits.put(shift, 2);
        bits.put(sums, 1);
        for (u32 c = sums ? 1u : 0u; c < 4; ++c)
            writeField(bits, kTerrainSplatSide, [&](usize i) { return static_cast<i32>(((t.splat[i] >> (c * 8)) & 255u) >> (c ? shift : 0u)); });
        if (!t.holes.empty())  // T26.10: tiles without one stay as they were; the reader finds a 0 or the end there
        {
            bits.put(1, 1);
            writeField(bits, kTerrainSide, [&](usize i) { return static_cast<i32>(t.holes[i]); });
        }
        bits.flush();
        return out;
    }

    bool decodeTerrainTile(std::span<const u8> data, TerrainTile& t)
    {
        BitReader bits(data.data(), data.data() + data.size());
        t.heights.resize(kSamples);
        t.splat.assign(kSplatSamples, 0u);
        t.bounds.resize(kPatches * 2);
        readField(bits, kTerrainSide, [&](usize i, i32 v) { t.heights[i] = v; });
        const u32 k = bits.get(5);
        for (u32 pz = 0; pz < kTerrainPatches; ++pz)
            for (u32 px = 0; px < kTerrainPatches; ++px)
            {
                i32 lo, hi;
                ownBounds(t.heights, px, pz, lo, hi);
                const usize i = (usize{ pz } * kTerrainPatches + px) * 2;
                t.bounds[i]     = lo - static_cast<i32>(bits.rice(k));
                t.bounds[i + 1] = hi + static_cast<i32>(bits.rice(k));
            }
        const u32 shift = bits.get(2), sums = bits.get(1);
        for (u32 c = sums ? 1u : 0u; c < 4; ++c)
            readField(bits, kTerrainSplatSide, [&](usize i, i32 v) { t.splat[i] |= ((static_cast<u32>(v) << (c ? shift : 0u)) & 255u) << (c * 8); });
        if (sums)
            for (u32& s : t.splat) s |= (255u - ((s >> 8) & 255u) - ((s >> 16) & 255u) - (s >> 24)) & 255u;
        if (bits.failed()) return false;
        t.holes.clear();
        if (bits.get(1) != 0u)
        {
            t.holes.resize(kSamples);
            readField(bits, kTerrainSide, [&](usize i, i32 v) { t.holes[i] = static_cast<i8>(std::clamp(v, -127, 127)); });
            return !bits.failed();
        }
        return true;
    }

    // =================================================================================
    // TerrainWriter
    // =================================================================================
    struct TerrainWriter::Impl
    {
        std::filesystem::path file, temp;
        std::ofstream out;
        u32 tiles{ 0 }, levels{ 0 };
        u64 key{ 0 };
        JobSystem* jobs{ nullptr };
        u64 position{ sizeof(WorldHeader) };
        u32 firstIndex[kTerrainMaxLevels + 1]{};
        struct Entry { u64 offset; u32 size, pad; };
        std::vector<Entry> index;

        // All of level 3 (4 m between samples): the coarser levels come from it in finish().
        Block<i32> heights3;
        Block<u32> splat3;
        std::vector<i32> bounds3;  // per patch of level 3
        u32 regions{ 0 };

        void each(usize n, const std::function<void(usize)>& fn)
        {
            if (jobs) jobs->parallelFor(n, 1, [&](usize b, usize e) { for (usize i = b; i < e; ++i) fn(i); });
            else for (usize i = 0; i < n; ++i) fn(i);
        }

        // Patch ranges of `count` x `count` patches from (px0, pz0): own samples and the finer level's ranges.
        static void bounds(const Block<i32>& h, i32 px0, i32 pz0, u32 count, const std::vector<i32>* finer, std::vector<i32>& out)
        {
            out.resize(usize{ count } * count * 2);
            for (u32 j = 0; j < count; ++j)
                for (u32 i = 0; i < count; ++i)
                {
                    i32 lo = INT32_MAX, hi = INT32_MIN;
                    const i32 x0 = (px0 + static_cast<i32>(i)) * 8, z0 = (pz0 + static_cast<i32>(j)) * 8;
                    for (i32 z = 0; z <= 8; ++z)
                        for (i32 x = 0; x <= 8; ++x) { const i32 v = h.at(x0 + x, z0 + z); lo = (std::min)(lo, v); hi = (std::max)(hi, v); }
                    if (finer)
                        for (u32 c = 0; c < 4; ++c)
                        {
                            const usize f = (usize{ j * 2 + (c >> 1) } * count * 2 + i * 2 + (c & 1)) * 2;
                            lo = (std::min)(lo, (*finer)[f]);
                            hi = (std::max)(hi, (*finer)[f + 1]);
                        }
                    const usize o = (usize{ j } * count + i) * 2;
                    out[o] = lo;
                    out[o + 1] = hi;
                }
        }

        // Compresses the count x count tiles from (tx0, tz0) of one level.
        void encode(u32 level, u32 tx0, u32 tz0, u32 count, const Block<i32>& h, const Block<u32>& s, const std::vector<i32>& b, std::vector<std::vector<u8>>& blobs)
        {
            blobs.resize(usize{ count } * count);
            each(blobs.size(), [&](usize n) {
                const u32 i = static_cast<u32>(n) % count, j = static_cast<u32>(n) / count;
                TerrainTile t;
                t.level = level; t.x = tx0 + i; t.z = tz0 + j;
                cutTile(h, static_cast<i32>(t.x * kTerrainQuads), static_cast<i32>(t.z * kTerrainQuads), kTerrainSide, t.heights);
                cutTile(s, static_cast<i32>(t.x * kTerrainSplatQuads), static_cast<i32>(t.z * kTerrainSplatQuads), kTerrainSplatSide, t.splat);
                t.bounds.resize(kPatches * 2);
                const usize row = usize{ count } * kTerrainPatches;
                for (u32 p = 0; p < kTerrainPatches; ++p)
                    std::memcpy(&t.bounds[usize{ p } * kTerrainPatches * 2], &b[((usize{ j } * kTerrainPatches + p) * row + usize{ i } * kTerrainPatches) * 2], kTerrainPatches * 2 * sizeof(i32));
                blobs[n] = encodeTerrainTile(t);
            });
        }
    };

    TerrainWriter::TerrainWriter(std::filesystem::path file, u32 tilesPerSide, u64 key, JobSystem* jobs) : m(std::make_unique<Impl>())
    {
        m->file = std::move(file);
        m->temp = m->file;
        m->temp += L".tmp";
        m->tiles  = tilesPerSide;
        m->levels = static_cast<u32>(std::bit_width(tilesPerSide));
        m->key    = key;
        m->jobs   = jobs;
        for (u32 l = 0; l < m->levels; ++l) m->firstIndex[l + 1] = m->firstIndex[l] + (tilesPerSide >> l) * (tilesPerSide >> l);
        m->index.resize(m->firstIndex[m->levels]);
        std::error_code ec;
        std::filesystem::create_directories(m->file.parent_path(), ec);
        m->out.open(m->temp, std::ios::binary | std::ios::trunc);
        const WorldHeader empty{};
        m->out.write(reinterpret_cast<const char*>(&empty), sizeof(empty));

        const u32 t3 = tilesPerSide / kTerrainRegionTiles;
        m->heights3.w = m->heights3.h = t3 * kTerrainQuads + 3;
        m->heights3.x0 = m->heights3.z0 = -1;
        m->heights3.v.resize(usize{ m->heights3.w } * m->heights3.h);
        m->splat3.w = m->splat3.h = t3 * kTerrainSplatQuads + 3;
        m->splat3.x0 = m->splat3.z0 = -1;
        m->splat3.v.resize(usize{ m->splat3.w } * m->splat3.h);
        m->bounds3.resize(usize{ t3 } * t3 * kPatches * 2);
    }

    TerrainWriter::~TerrainWriter()
    {
        if (m && m->out.is_open())
        {
            m->out.close();
            std::error_code ec;
            std::filesystem::remove(m->temp, ec);
        }
    }

    void TerrainWriter::append(u32 level, u32 x, u32 z, const std::vector<u8>& blob)
    {
        m->index[m->firstIndex[level] + z * (m->tiles >> level) + x] = { m->position, static_cast<u32>(blob.size()), 0 };
        m->out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
        m->position += blob.size();
    }

    void TerrainWriter::addRegion(u32 rx, u32 rz, const i32* heights, const u32* splat)
    {
        Block<i32> h[4];
        Block<u32> s[4];
        std::vector<i32> b[4];
        constexpr i32 kMargin[4] = { 16, 7, 3, 1 }, kSplatMargin[4] = { 15, 7, 3, 1 };
        const auto last = [&](u32 level, u32 quads) { return static_cast<i32>((m->tiles >> level) * quads); };
        for (u32 l = 0; l < 4; ++l)
        {
            const i32 across = static_cast<i32>(kTerrainRegionTiles * kTerrainQuads >> l), splatAcross = across / 2;
            const i32 x0 = static_cast<i32>(rx) * across, z0 = static_cast<i32>(rz) * across;
            const u32 side = static_cast<u32>(across + 1 + 2 * kMargin[l]), splatSide = static_cast<u32>(splatAcross + 1 + 2 * kSplatMargin[l]);
            if (l == 0)
            {
                h[0] = { x0 - kMargin[0], z0 - kMargin[0], side, side, std::vector<i32>(heights, heights + usize{ side } * side) };
                s[0] = { x0 / 2 - kSplatMargin[0], z0 / 2 - kSplatMargin[0], splatSide, splatSide, std::vector<u32>(splat, splat + usize{ splatSide } * splatSide) };
                h[0].clampOutside(last(0, kTerrainQuads));
                s[0].clampOutside(last(0, kTerrainSplatQuads));
            }
            else
            {
                h[l - 1].downsample(h[l], x0 - kMargin[l], z0 - kMargin[l], side, last(l, kTerrainQuads), HeightTent{}, m->jobs);
                s[l - 1].downsample(s[l], x0 / 2 - kSplatMargin[l], z0 / 2 - kSplatMargin[l], splatSide, last(l, kTerrainSplatQuads), SplatTent{}, m->jobs);
            }
            const u32 patches = static_cast<u32>(across) / kTerrainPatchQuads;
            Impl::bounds(h[l], x0 / 8, z0 / 8, patches, l ? &b[l - 1] : nullptr, b[l]);
            const u32 count = kTerrainRegionTiles >> l;
            std::vector<std::vector<u8>> blobs;
            m->encode(l, rx * count, rz * count, count, h[l], s[l], b[l], blobs);
            for (u32 n = 0; n < blobs.size(); ++n) append(l, rx * count + n % count, rz * count + n / count, blobs[n]);
        }
        const auto copy = [](auto& to, const auto& from) {
            for (u32 j = 0; j < from.h; ++j)
                std::memcpy(&to.at(from.x0, from.z0 + static_cast<i32>(j)), &from.v[usize{ j } * from.w], from.w * sizeof(from.v[0]));
        };
        copy(m->heights3, h[3]);
        copy(m->splat3, s[3]);
        const usize row = usize{ m->tiles / kTerrainRegionTiles } * kTerrainPatches;
        for (u32 p = 0; p < kTerrainPatches; ++p)
            std::memcpy(&m->bounds3[((usize{ rz } * kTerrainPatches + p) * row + usize{ rx } * kTerrainPatches) * 2], &b[3][usize{ p } * kTerrainPatches * 2], kTerrainPatches * 2 * sizeof(i32));
        ++m->regions;
    }

    bool TerrainWriter::finish(std::string& error)
    {
        const u32 t3 = m->tiles / kTerrainRegionTiles;
        if (m->regions != t3 * t3) { error = std::format("{} of {} regions written", m->regions, t3 * t3); return false; }
        for (u32 l = 4; l < m->levels; ++l)
        {
            const u32 count = m->tiles >> l;
            Block<i32> h;
            Block<u32> s;
            std::vector<i32> b;
            // The outermost samples need one more ring than the finer level stores: outside the world it repeats the edge.
            const auto wide = [](const auto& from) {
                std::remove_cvref_t<decltype(from)> w;
                w.x0 = w.z0 = -3;
                w.w = w.h = from.w + 4;
                w.v.resize(usize{ w.w } * w.h);
                const i32 end = from.x0 + static_cast<i32>(from.w) - 1;
                for (i32 z = w.z0; z < w.z0 + static_cast<i32>(w.h); ++z)
                    for (i32 x = w.x0; x < w.x0 + static_cast<i32>(w.w); ++x) w.at(x, z) = from.at(std::clamp(x, from.x0, end), std::clamp(z, from.z0, end));
                return w;
            };
            wide(m->heights3).downsample(h, -1, -1, count * kTerrainQuads + 3, static_cast<i32>(count * kTerrainQuads), HeightTent{}, m->jobs);
            wide(m->splat3).downsample(s, -1, -1, count * kTerrainSplatQuads + 3, static_cast<i32>(count * kTerrainSplatQuads), SplatTent{}, m->jobs);
            Impl::bounds(h, 0, 0, count * kTerrainPatches, &m->bounds3, b);
            std::vector<std::vector<u8>> blobs;
            m->encode(l, 0, 0, count, h, s, b, blobs);
            for (u32 n = 0; n < blobs.size(); ++n) append(l, n % count, n / count, blobs[n]);
            m->heights3 = std::move(h);
            m->splat3   = std::move(s);
            m->bounds3  = std::move(b);
        }
        while (m->position % 16) { m->out.put(0); ++m->position; }
        const WorldHeader header{ kWorldMagic, kVersion, m->key, m->position, m->tiles, static_cast<u32>(m->index.size()) };
        m->out.write(reinterpret_cast<const char*>(m->index.data()), static_cast<std::streamsize>(m->index.size() * sizeof(Impl::Entry)));
        m->out.seekp(0);
        m->out.write(reinterpret_cast<const char*>(&header), sizeof(header));
        m->out.flush();
        const bool good = m->out.good();
        m->out.close();
        std::error_code ec;
        if (good)
        {
            std::filesystem::rename(m->temp, m->file, ec);
            if (!ec) return true;
        }
        error = good ? ec.message() : "write failed (disk full?)";
        std::filesystem::remove(m->temp, ec);
        return false;
    }

    // =================================================================================
    // TerrainStore
    // =================================================================================
    std::shared_ptr<TerrainStore> TerrainStore::open(const std::filesystem::path& file, u64 key)
    {
        const HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (f == INVALID_HANDLE_VALUE) return nullptr;
        std::shared_ptr<TerrainStore> s(new TerrainStore());
        s->m_path = file;
        s->m_file = f;
        LARGE_INTEGER size{};
        GetFileSizeEx(f, &size);
        s->m_fileSize = static_cast<u64>(size.QuadPart);
        if (s->m_fileSize < sizeof(WorldHeader)) return nullptr;
        s->m_mapping = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (s->m_mapping) s->m_data = static_cast<const u8*>(MapViewOfFile(s->m_mapping, FILE_MAP_READ, 0, 0, 0));
        if (!s->m_data) return nullptr;
        WorldHeader h{};
        std::memcpy(&h, s->m_data, sizeof(h));
        if (h.magic != kWorldMagic || h.version != kVersion || (key && h.key != key) || !std::has_single_bit(h.tilesPerSide) || h.tilesPerSide < kTerrainRegionTiles) return nullptr;
        s->m_key    = h.key;
        s->m_tiles  = h.tilesPerSide;
        s->m_levels = static_cast<u32>(std::bit_width(h.tilesPerSide));
        if (s->m_levels > kTerrainMaxLevels) return nullptr;
        for (u32 l = 0; l < s->m_levels; ++l) s->m_firstIndex[l + 1] = s->m_firstIndex[l] + (h.tilesPerSide >> l) * (h.tilesPerSide >> l);
        if (h.tileCount != s->m_firstIndex[s->m_levels] || h.indexOffset % alignof(Entry) != 0 || h.indexOffset + u64{ h.tileCount } * sizeof(Entry) > s->m_fileSize) return nullptr;
        s->m_index = reinterpret_cast<const Entry*>(s->m_data + h.indexOffset);
        return s;
    }

    TerrainStore::~TerrainStore()
    {
        if (m_data) UnmapViewOfFile(m_data);
        if (m_mapping) CloseHandle(m_mapping);
        if (m_file) CloseHandle(m_file);
    }

    TerrainTilePtr TerrainStore::remember(u64 key, TerrainTilePtr tile)
    {
        // The caller holds the mutex.
        if (const auto it = m_cache.find(key); it != m_cache.end()) return it->second.tile;  // another thread was faster
        m_order.push_front(key);
        m_cache[key] = { tile, m_order.begin() };
        while (m_cache.size() > m_cacheTiles)
        {
            m_cache.erase(m_order.back());
            m_order.pop_back();
        }
        return tile;
    }

    TerrainTilePtr TerrainStore::tile(u32 level, u32 x, u32 z)
    {
        const u64 key = terrainTileKey(level, x, z);
        std::vector<u8> blob;
        u64 revision;
        {
            std::scoped_lock lock(m_mutex);
            const auto e = m_edited.find(key);
            if (e != m_edited.end() && e->second.tile) return e->second.tile;
            if (const auto it = m_cache.find(key); it != m_cache.end())
            {
                m_order.splice(m_order.begin(), m_order, it->second.order);
                return it->second.tile;
            }
            if (e != m_edited.end()) blob = e->second.blob;
            revision = m_revision;
        }
        std::span<const u8> data = blob;
        if (blob.empty())
        {
            const Entry& e = m_index[indexOf(level, x, z)];
            if (e.offset <= m_fileSize && e.size <= m_fileSize - e.offset) data = { m_data + e.offset, e.size };
        }
        auto t = std::make_shared<TerrainTile>();
        t->level = level;
        t->x = x;
        t->z = z;
        const bool good = !data.empty() && decodeTerrainTile(data, *t);
        std::scoped_lock lock(m_mutex);
        if (!good)
        {
            if (!m_damageLogged) ACH_LOG_ERROR("Terrain", "Tile {} {},{} of '{}' is damaged: flat ground instead. Generate the terrain again.", level, x, z, m_path.string());
            m_damageLogged = true;
            t->heights.assign(kSamples, 0);
            t->splat.assign(kSplatSamples, 0x000000FFu);
            t->bounds.assign(kPatches * 2, 0);
            t->holes.clear();
        }
        if (revision != m_revision)  // edited meanwhile: what was decoded may be old
        {
            const auto e = m_edited.find(key);
            if (e != m_edited.end() && e->second.tile) return e->second.tile;
        }
        return remember(key, std::move(t));
    }

    f32 TerrainStore::height(f64 x, f64 z, u32 level)
    {
        const f64 inv = 1.0 / (static_cast<f64>(kTerrainSpacing) * static_cast<f64>(1u << level));
        const f64 last = static_cast<f64>(quadsPerSide(level));
        const f64 gx = std::clamp(x * inv, 0.0, last), gz = std::clamp(z * inv, 0.0, last);
        const i32 ix = (std::min)(static_cast<i32>(gx), static_cast<i32>(last) - 1), iz = (std::min)(static_cast<i32>(gz), static_cast<i32>(last) - 1);
        const f32 fx = static_cast<f32>(gx - ix), fz = static_cast<f32>(gz - iz);
        const TerrainTilePtr t = tile(level, static_cast<u32>(ix) / kTerrainQuads, static_cast<u32>(iz) / kTerrainQuads);
        const i32 lx = ix % static_cast<i32>(kTerrainQuads), lz = iz % static_cast<i32>(kTerrainQuads);
        const f32 a = static_cast<f32>(t->height(lx, lz)), d = static_cast<f32>(t->height(lx + 1, lz + 1));
        // The two triangles of a quad share the diagonal (0, 0) - (1, 1).
        const f32 h = fz > fx ? a + (static_cast<f32>(t->height(lx, lz + 1)) - a) * fz + (d - static_cast<f32>(t->height(lx, lz + 1))) * fx
                              : a + (static_cast<f32>(t->height(lx + 1, lz)) - a) * fx + (d - static_cast<f32>(t->height(lx + 1, lz))) * fz;
        return h * kTerrainHeightStep;
    }

    bool TerrainStore::holesIn(f64 x0, f64 z0, f64 x1, f64 z1)
    {
        if (!anyHoles()) return false;
        const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing);
        const i32 last = static_cast<i32>(tilesPerSide(0)) - 1;
        const auto index = [&](f64 v) { return std::clamp(static_cast<i32>(std::floor(v / size)), 0, last); };
        for (i32 z = index(z0); z <= index(z1); ++z)
            for (i32 x = index(x0); x <= index(x1); ++x)
                if (!tile(0, static_cast<u32>(x), static_cast<u32>(z))->holes.empty()) return true;
        return false;
    }

    bool TerrainStore::hole(f64 x, f64 z)
    {
        if (!anyHoles()) return false;
        const f64 inv = 1.0 / static_cast<f64>(kTerrainSpacing), last = static_cast<f64>(quadsPerSide(0));
        const f64 gx = x * inv, gz = z * inv;
        if (!(gx >= 0.0 && gz >= 0.0 && gx <= last && gz <= last)) return false;
        const i32 ix = (std::min)(static_cast<i32>(gx), static_cast<i32>(last) - 1), iz = (std::min)(static_cast<i32>(gz), static_cast<i32>(last) - 1);
        const TerrainTilePtr t = tile(0, static_cast<u32>(ix) / kTerrainQuads, static_cast<u32>(iz) / kTerrainQuads);
        if (t->holes.empty()) return false;
        const f32 fx = static_cast<f32>(gx - ix), fz = static_cast<f32>(gz - iz);
        const i8* s = &t->holes[static_cast<usize>(iz % static_cast<i32>(kTerrainQuads) + 1) * kTerrainSide + static_cast<usize>(ix % static_cast<i32>(kTerrainQuads) + 1)];
        const f32 a = s[0], d = s[kTerrainSide + 1], b = s[1], c = s[kTerrainSide];
        return (fz > fx ? a + (c - a) * fz + (d - c) * fx : a + (b - a) * fx + (d - b) * fz) > 0.0f;
    }

    bool TerrainStore::raycast(const f64 o[3], const f32 dir[3], f32 maxDistance, f32& hit, bool closed)
    {
        const bool open = !closed && anyHoles();
        const f64 size = worldSize();
        const auto above = [&](f32 t, u32 level) { return static_cast<f32>(o[1] + f64{ dir[1] } * t) - height(o[0] + f64{ dir[0] } * t, o[2] + f64{ dir[2] } * t, level); };
        const auto inside = [&](f32 t) {
            const f64 x = o[0] + f64{ dir[0] } * t, z = o[2] + f64{ dir[2] } * t;
            return x >= 0.0 && z >= 0.0 && x <= size && z <= size;
        };
        f32 prev = 0.0f;
        bool wasAbove = !inside(0.0f) || above(0.0f, 0) >= 0.0f;
        for (f32 t = 0.0f; t < maxDistance;)
        {
            const u32 level = (std::min)(static_cast<u32>(std::bit_width(static_cast<u32>(t / 128.0f))), m_levels - 1);
            f32 gap = 0.0f;
            const bool in = inside(t);
            if (in) gap = above(t, level);
            if (open && in && t > 0.0f && gap >= 0.0f && !wasAbove)  // T26.10: up through the ground, from a cave
            {
                f32 lo = prev, hi = t;
                for (u32 i = 0; i < 20; ++i)
                {
                    const f32 mid = 0.5f * (lo + hi);
                    (above(mid, level) >= 0.0f ? hi : lo) = mid;
                }
                if (!hole(o[0] + f64{ dir[0] } * hi, o[2] + f64{ dir[2] } * hi)) { hit = hi; return true; }
            }
            if (open && in && gap < 0.0f && !wasAbove)
            {
                prev = t;
                t += (std::max)(kTerrainSpacing * static_cast<f32>(1u << level), -gap * 0.35f);
                continue;
            }
            if (in && gap < 0.0f)
            {
                if (!wasAbove) return false;  // started below the ground
                f32 lo = prev, hi = t;
                for (u32 i = 0; i < 20; ++i)
                {
                    const f32 mid = 0.5f * (lo + hi);
                    (inside(mid) && above(mid, level) < 0.0f ? hi : lo) = mid;
                }
                if (open && hole(o[0] + f64{ dir[0] } * hi, o[2] + f64{ dir[2] } * hi))  // down through a hole
                {
                    wasAbove = false;
                    prev = t;
                    t += kTerrainSpacing;
                    continue;
                }
                hit = hi;
                return true;
            }
            wasAbove = true;
            prev = t;
            const f32 quad = kTerrainSpacing * static_cast<f32>(1u << level);
            t += in ? (std::max)(quad, gap * 0.35f) : 8.0f;  // slopes up to about 70 degrees cannot be stepped over
        }
        return false;
    }

    void TerrainStore::readHeights(u32 level, i32 x0, i32 z0, u32 width, u32 height, std::vector<i32>& out)
    {
        out.resize(usize{ width } * height);
        const i32 last = quadsPerSide(level), q = static_cast<i32>(kTerrainQuads);
        TerrainTilePtr t;
        for (u32 j = 0; j < height; ++j)
        {
            const i32 z = std::clamp(z0 + static_cast<i32>(j), 0, last), tz = (std::min)(z / q, last / q - 1);
            for (u32 i = 0; i < width; ++i)
            {
                const i32 x = std::clamp(x0 + static_cast<i32>(i), 0, last), tx = (std::min)(x / q, last / q - 1);
                if (!t || t->x != static_cast<u32>(tx) || t->z != static_cast<u32>(tz)) t = tile(level, static_cast<u32>(tx), static_cast<u32>(tz));
                out[usize{ j } * width + i] = t->height(x - tx * q, z - tz * q);
            }
        }
    }

    // ---- sculpting ---------------------------------------------------------------------
    struct TerrainStore::Work
    {
        TerrainStore& store;
        std::unordered_map<u64, std::shared_ptr<TerrainTile>> tiles;

        const TerrainTile& read(u32 level, u32 x, u32 z)
        {
            const u64 key = terrainTileKey(level, x, z);
            if (const auto it = tiles.find(key); it != tiles.end()) return *it->second;
            held = store.tile(level, x, z);
            return *held;
        }
        TerrainTile& write(u32 level, u32 x, u32 z)
        {
            auto& t = tiles[terrainTileKey(level, x, z)];
            if (!t) t = std::make_shared<TerrainTile>(*store.tile(level, x, z));  // readers keep the old copy
            return *t;
        }
        TerrainTilePtr held;

        // Holes of a tile without any: an empty field.
        template <class T, class Tile> static auto& field(Tile& t)
        {
            if constexpr (std::is_same_v<T, i32>) return t.heights;
            else if constexpr (std::is_same_v<T, i8>) return t.holes;
            else return t.splat;
        }

        // Samples x0 .. x1 of a level, clamped to the world.
        template <class T>
        void gather(u32 level, i32 x0, i32 z0, i32 x1, i32 z1, i32 quads, Block<T>& b)
        {
            b.x0 = x0; b.z0 = z0;
            b.w = static_cast<u32>(x1 - x0 + 1);
            b.h = static_cast<u32>(z1 - z0 + 1);
            b.v.resize(usize{ b.w } * b.h);
            const i32 count = static_cast<i32>(store.tilesPerSide(level)), last = count * quads;
            for (i32 tz = (std::min)(std::clamp(z0, 0, last) / quads, count - 1); tz <= (std::min)(std::clamp(z1, 0, last) / quads, count - 1); ++tz)
                for (i32 tx = (std::min)(std::clamp(x0, 0, last) / quads, count - 1); tx <= (std::min)(std::clamp(x1, 0, last) / quads, count - 1); ++tx)
                {
                    const std::vector<T>& f = field<T>(read(level, static_cast<u32>(tx), static_cast<u32>(tz)));
                    for (i32 z = z0; z <= z1; ++z)
                    {
                        const i32 cz = std::clamp(z, 0, last) - tz * quads;
                        if (cz < 0 || cz > quads) continue;
                        for (i32 x = x0; x <= x1; ++x)
                        {
                            const i32 cx = std::clamp(x, 0, last) - tx * quads;
                            if (cx < 0 || cx > quads) continue;
                            if constexpr (std::is_same_v<T, i8>) if (f.empty()) { b.at(x, z) = kTerrainNoHole; continue; }
                            b.at(x, z) = f[static_cast<usize>(cz + 1) * static_cast<usize>(quads + 3) + static_cast<usize>(cx + 1)];
                        }
                    }
                }
        }

        // Stores a block in every tile that holds one of its samples, borders and the repeated world edge included.
        template <class T>
        void scatter(u32 level, i32 quads, const Block<T>& b)
        {
            const i32 count = static_cast<i32>(store.tilesPerSide(level)), last = count * quads;
            const i32 x1 = b.x0 + static_cast<i32>(b.w) - 1, z1 = b.z0 + static_cast<i32>(b.h) - 1;
            for (i32 tz = (std::max)(floorDiv(b.z0 - 2, quads), 0); tz <= (std::min)((z1 + 1) / quads, count - 1); ++tz)
                for (i32 tx = (std::max)(floorDiv(b.x0 - 2, quads), 0); tx <= (std::min)((x1 + 1) / quads, count - 1); ++tx)
                {
                    std::vector<T>& f = field<T>(write(level, static_cast<u32>(tx), static_cast<u32>(tz)));
                    if constexpr (std::is_same_v<T, i8>) if (f.empty()) f.assign(kSamples, kTerrainNoHole);
                    for (i32 lz = -1; lz <= quads + 1; ++lz)
                    {
                        const i32 z = std::clamp(tz * quads + lz, 0, last);
                        if (z < b.z0 || z > z1) continue;
                        for (i32 lx = -1; lx <= quads + 1; ++lx)
                        {
                            const i32 x = std::clamp(tx * quads + lx, 0, last);
                            if (x >= b.x0 && x <= x1) f[static_cast<usize>(lz + 1) * static_cast<usize>(quads + 3) + static_cast<usize>(lx + 1)] = b.at(x, z);
                        }
                    }
                }
        }
    };

    template <class T, class Tent>
    void TerrainStore::rebuildAbove(Work& work, i32 x0, i32 z0, i32 x1, i32 z1, u32 quads, Tent tent)
    {
        const i32 q = static_cast<i32>(quads);
        for (u32 l = 1; l < m_levels; ++l)
        {
            const i32 last = static_cast<i32>(tilesPerSide(l) * quads);
            x0 = std::clamp(floorDiv(x0, 2), 0, last);  // sample i reads 2i - 1 .. 2i + 1
            z0 = std::clamp(floorDiv(z0, 2), 0, last);
            x1 = std::clamp((x1 + 1) / 2, 0, last);
            z1 = std::clamp((z1 + 1) / 2, 0, last);
            Block<T> fine, coarse;
            work.gather(l - 1, x0 * 2 - 1, z0 * 2 - 1, x1 * 2 + 1, z1 * 2 + 1, q, fine);
            coarse.x0 = x0; coarse.z0 = z0;
            coarse.w = static_cast<u32>(x1 - x0 + 1);
            coarse.h = static_cast<u32>(z1 - z0 + 1);
            coarse.v.resize(usize{ coarse.w } * coarse.h);
            const auto at = [&](i32 x, i32 z) { return std::as_const(fine).at(x, z); };
            for (i32 z = z0; z <= z1; ++z)
                for (i32 x = x0; x <= x1; ++x) coarse.at(x, z) = tent(at, x * 2, z * 2);
            work.scatter(l, q, coarse);
        }
    }

    void TerrainStore::editHeights(i32 x0, i32 z0, i32 x1, i32 z1, const HeightEdit& fn)
    {
        const i32 last = quadsPerSide(0);
        x0 = (std::max)(x0, 0); z0 = (std::max)(z0, 0);
        x1 = (std::min)(x1, last); z1 = (std::min)(z1, last);
        if (x1 < x0 || z1 < z0) return;
        Work work{ *this, {}, {} };
        Block<i32> b;
        work.gather(0, x0, z0, x1, z1, static_cast<i32>(kTerrainQuads), b);
        const std::vector<i32> before = b.v;
        fn(x0, z0, b.w, b.h, b.v);
        if (b.v == before) return;
        work.scatter(0, static_cast<i32>(kTerrainQuads), b);
        rebuildAbove<i32>(work, x0, z0, x1, z1, kTerrainQuads, HeightTent{});

        // Patch ranges, finest level first: a patch covers its own samples and its four children.
        const i32 per = static_cast<i32>(kTerrainPatches);
        for (u32 l = 0; l < m_levels; ++l)
        {
            const i32 end = static_cast<i32>(tilesPerSide(l)) * per - 1;
            const i32 px0 = std::clamp(floorDiv(x0 - 1, 8), 0, end), pz0 = std::clamp(floorDiv(z0 - 1, 8), 0, end);
            const i32 px1 = std::clamp((x1 + 1) / 8, 0, end), pz1 = std::clamp((z1 + 1) / 8, 0, end);
            for (i32 pz = pz0; pz <= pz1; ++pz)
                for (i32 px = px0; px <= px1; ++px)
                {
                    TerrainTile& t = work.write(l, static_cast<u32>(px / per), static_cast<u32>(pz / per));
                    i32 lo, hi;
                    ownBounds(t.heights, static_cast<u32>(px % per), static_cast<u32>(pz % per), lo, hi);
                    if (l > 0)
                        for (i32 c = 0; c < 4; ++c)
                        {
                            const i32 cx = px * 2 + (c & 1), cz = pz * 2 + (c >> 1);
                            const TerrainTile& f = work.read(l - 1, static_cast<u32>(cx / per), static_cast<u32>(cz / per));
                            const usize i = static_cast<usize>((cz % per) * per + cx % per) * 2;
                            lo = (std::min)(lo, f.bounds[i]);
                            hi = (std::max)(hi, f.bounds[i + 1]);
                        }
                    const usize i = static_cast<usize>((pz % per) * per + px % per) * 2;
                    t.bounds[i] = lo;
                    t.bounds[i + 1] = hi;
                }
            x0 = floorDiv(x0 - 1, 2); z0 = floorDiv(z0 - 1, 2);
            x1 = (x1 + 2) / 2; z1 = (z1 + 2) / 2;
        }
        commit(work);
    }

    void TerrainStore::editSplat(i32 x0, i32 z0, i32 x1, i32 z1, const SplatEdit& fn)
    {
        const i32 last = static_cast<i32>(tilesPerSide(0) * kTerrainSplatQuads);
        x0 = (std::max)(x0, 0); z0 = (std::max)(z0, 0);
        x1 = (std::min)(x1, last); z1 = (std::min)(z1, last);
        if (x1 < x0 || z1 < z0) return;
        Work work{ *this, {}, {} };
        Block<u32> b;
        work.gather(0, x0, z0, x1, z1, static_cast<i32>(kTerrainSplatQuads), b);
        const std::vector<u32> before = b.v;
        fn(x0, z0, b.w, b.h, b.v);
        if (b.v == before) return;
        work.scatter(0, static_cast<i32>(kTerrainSplatQuads), b);
        rebuildAbove<u32>(work, x0, z0, x1, z1, kTerrainSplatQuads, SplatTent{});
        commit(work);
    }

    void TerrainStore::editHoles(i32 x0, i32 z0, i32 x1, i32 z1, const HoleEdit& fn)
    {
        const i32 last = quadsPerSide(0);
        x0 = (std::max)(x0, 0); z0 = (std::max)(z0, 0);
        x1 = (std::min)(x1, last); z1 = (std::min)(z1, last);
        if (x1 < x0 || z1 < z0) return;
        Work work{ *this, {}, {} };
        Block<i8> b;
        work.gather(0, x0, z0, x1, z1, static_cast<i32>(kTerrainQuads), b);
        const std::vector<i8> before = b.v;
        fn(x0, z0, b.w, b.h, b.v);
        if (b.v == before) return;
        work.scatter(0, static_cast<i32>(kTerrainQuads), b);
        // Distances: a coarser level has every second sample.
        rebuildAbove<i8>(work, x0, z0, x1, z1, kTerrainQuads, [](const auto& at, i32 x, i32 z) { return at(x, z); });
        for (auto& [key, t] : work.tiles)
            if (std::ranges::all_of(t->holes, [](i8 v) { return v <= 0; })) t->holes.clear();
        commit(work);
        std::scoped_lock lock(m_mutex);
        updateHoles();
    }

    void TerrainStore::updateHoles()
    {
        bool any = false;
        for (const auto& [key, e] : m_edited)
            if (e.tile ? !e.tile->holes.empty() : e.holes) { any = true; break; }
        m_holes.store(any, std::memory_order_relaxed);
    }

    void TerrainStore::commit(Work& work)
    {
        std::scoped_lock lock(m_mutex);
        for (auto& [key, t] : work.tiles)
        {
            if (const auto it = m_cache.find(key); it != m_cache.end())
            {
                m_order.erase(it->second.order);
                m_cache.erase(it);
            }
            Edited& e = m_edited[key];
            e.tile = std::move(t);
            e.blob.clear();
            m_changes.push_back(key);
        }
        ++m_revision;
        m_unsaved = true;
    }

    void TerrainStore::changesSince(u64& cursor, std::vector<u64>& keys)
    {
        std::scoped_lock lock(m_mutex);
        for (; cursor < m_changes.size(); ++cursor)
            if (std::find(keys.begin(), keys.end(), m_changes[static_cast<usize>(cursor)]) == keys.end()) keys.push_back(m_changes[static_cast<usize>(cursor)]);
    }

    usize TerrainStore::editedTiles() const
    {
        std::scoped_lock lock(m_mutex);
        return m_edited.size();
    }

    bool TerrainStore::saveEdits(const std::filesystem::path& file, std::string& error, bool copy)
    {
        std::scoped_lock lock(m_mutex);
        std::error_code ec;
        if (m_edited.empty()) return true;
        std::filesystem::path temp = file;
        temp += L".tmp";
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        const EditHeader h{ kEditMagic, kVersion, m_key, static_cast<u32>(m_edited.size()), 0 };
        out.write(reinterpret_cast<const char*>(&h), sizeof(h));
        std::vector<u64> keys;
        for (const auto& [key, e] : m_edited) keys.push_back(key);
        std::sort(keys.begin(), keys.end());
        for (const u64 key : keys)
        {
            Edited& e = m_edited[key];
            if (e.tile)
            {
                e.blob = encodeTerrainTile(*e.tile);
                e.holes = !e.tile->holes.empty();
                remember(key, std::exchange(e.tile, nullptr));
            }
            const EditRecord r{ key, static_cast<u32>(e.blob.size()), e.holes ? 1u : 0u };
            out.write(reinterpret_cast<const char*>(&r), sizeof(r));
            out.write(reinterpret_cast<const char*>(e.blob.data()), static_cast<std::streamsize>(e.blob.size()));
        }
        out.flush();
        const bool good = out.good();
        out.close();
        if (good) std::filesystem::rename(temp, file, ec);
        if (!good || ec)
        {
            error = good ? ec.message() : "write failed";
            std::filesystem::remove(temp, ec);
            return false;
        }
        if (!copy) m_unsaved = false;
        return true;
    }

    bool TerrainStore::loadEdits(const std::filesystem::path& file, std::string& error)
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) return true;  // nothing was sculpted
        EditHeader h{};
        in.read(reinterpret_cast<char*>(&h), sizeof(h));
        if (!in || h.magic != kEditMagic || h.version != kVersion) { error = "not a terrain edits file of this version"; return false; }
        if (h.key != m_key) { error = "it was made for a terrain with other settings"; return false; }
        std::unordered_map<u64, Edited> loaded;
        for (u32 i = 0; i < h.count; ++i)
        {
            EditRecord r{};
            in.read(reinterpret_cast<char*>(&r), sizeof(r));
            const u32 level = static_cast<u32>(r.key >> 40), z = static_cast<u32>(r.key >> 20) & 0xFFFFFu, x = static_cast<u32>(r.key) & 0xFFFFFu;
            if (!in || level >= m_levels || x >= tilesPerSide(level) || z >= tilesPerSide(level) || r.size > (1u << 22)) { error = "damaged"; return false; }
            Edited e;
            e.blob.resize(r.size);
            in.read(reinterpret_cast<char*>(e.blob.data()), r.size);
            if (!in) { error = "damaged"; return false; }
            e.holes = r.holes != 0;
            loaded.emplace(r.key, std::move(e));
        }
        std::scoped_lock lock(m_mutex);
        for (auto& [key, e] : loaded)
        {
            if (const auto it = m_cache.find(key); it != m_cache.end())
            {
                m_order.erase(it->second.order);
                m_cache.erase(it);
            }
            m_changes.push_back(key);
        }
        m_edited = std::move(loaded);
        updateHoles();
        ++m_revision;
        m_unsaved = false;
        return true;
    }

    // =================================================================================
    // Self-test
    // =================================================================================
    std::string checkTerrainTiles(JobSystem* jobs)
    {
        const std::filesystem::path dir = derivedDataDirectory() / L"SelfTest";
        const std::filesystem::path file = dir / L"terrain.achterrain", edits = dir / L"terrain.edits";
        constexpr u32 kTiles = 16;
        constexpr i32 kLast = static_cast<i32>(kTiles * kTerrainQuads);
        const auto heightAt = [](i32 x, i32 z) {
            const f64 fx = x * 0.013, fz = z * 0.011;
            return static_cast<i32>(std::lround(40000.0 * std::sin(fx * 0.11) * std::cos(fz * 0.09) + 900.0 * std::sin(fx + 2.0 * std::sin(fz)))) + ((x * 7 + z * 13) & 3);
        };
        const auto splatAt = [](i32 x, i32 z) {
            const u32 rock = static_cast<u32>((x * 3 + z) & 15) * 8u, dirt = static_cast<u32>((x >> 3) & 7) * 8u;
            return (255u - rock - dirt) | (rock << 8) | (dirt << 16);
        };
        std::string error;
        const auto run = [&]() -> std::string {
            {
                TerrainWriter writer(file, kTiles, 42, jobs);
                std::vector<i32> h(usize{ kTerrainRegionSide } * kTerrainRegionSide);
                std::vector<u32> s(usize{ kTerrainSplatRegionSide } * kTerrainSplatRegionSide);
                for (u32 r = 0; r < 4; ++r)
                {
                    const i32 x0 = static_cast<i32>((r & 1) * 2048) - 16, z0 = static_cast<i32>((r >> 1) * 2048) - 16;
                    for (u32 j = 0; j < kTerrainRegionSide; ++j)
                        for (u32 i = 0; i < kTerrainRegionSide; ++i) h[usize{ j } * kTerrainRegionSide + i] = heightAt(x0 + static_cast<i32>(i), z0 + static_cast<i32>(j));
                    const i32 sx0 = static_cast<i32>((r & 1) * 1024) - 15, sz0 = static_cast<i32>((r >> 1) * 1024) - 15;
                    for (u32 j = 0; j < kTerrainSplatRegionSide; ++j)
                        for (u32 i = 0; i < kTerrainSplatRegionSide; ++i) s[usize{ j } * kTerrainSplatRegionSide + i] = splatAt(std::clamp(sx0 + static_cast<i32>(i), 0, kLast / 2), std::clamp(sz0 + static_cast<i32>(j), 0, kLast / 2));
                    writer.addRegion(r & 1, r >> 1, h.data(), s.data());
                }
                if (!writer.finish(error)) return error;
            }
            if (TerrainStore::open(file, 43)) return "a file with another key opened";
            const auto store = TerrainStore::open(file, 42);
            if (!store) return "the world file does not open";
            store->setCacheBudget(400);

            // Every tile's samples, borders included, must be what the rule gives: used for the fresh world and after sculpting.
            const auto verify = [&](const char* when) -> std::string {
                std::atomic<u32> bad{ 0 };
                for (u32 l = 0; l < store->levels(); ++l)
                {
                    const u32 n = store->tilesPerSide(l);
                    const auto check = [&](usize b, usize e) {
                        for (usize k = b; k < e; ++k)
                        {
                            const u32 tx = static_cast<u32>(k) % n, tz = static_cast<u32>(k) / n;
                            const TerrainTilePtr t = store->tile(l, tx, tz);
                            std::vector<i32> want;
                            store->readHeights(l, static_cast<i32>(tx * kTerrainQuads) - 1, static_cast<i32>(tz * kTerrainQuads) - 1, kTerrainSide, kTerrainSide, want);
                            if (want != t->heights) { bad |= 1u; continue; }  // a neighbour disagrees
                            if (l > 0)
                            {
                                std::vector<i32> fine;
                                const i32 fx = static_cast<i32>(tx * 512) - 1, fz = static_cast<i32>(tz * 512) - 1;
                                store->readHeights(l - 1, fx, fz, 515, 515, fine);
                                const auto at = [&](i32 x, i32 z) { return fine[static_cast<usize>(z - fz) * 515 + static_cast<usize>(x - fx)]; };
                                for (i32 z = 0; z <= 256; ++z)
                                    for (i32 x = 0; x <= 256; ++x)
                                        if (t->height(x, z) != HeightTent{}(at, static_cast<i32>(tx * 512) + x * 2, static_cast<i32>(tz * 512) + z * 2)) bad |= 2u;
                            }
                            for (u32 p = 0; p < kPatches; ++p)
                            {
                                i32 lo, hi;
                                ownBounds(t->heights, p % kTerrainPatches, p / kTerrainPatches, lo, hi);
                                if (l > 0)
                                {
                                    const u32 cx = tx * kTerrainPatches * 2 + (p % kTerrainPatches) * 2, cz = tz * kTerrainPatches * 2 + (p / kTerrainPatches) * 2;
                                    const TerrainTilePtr f = store->tile(l - 1, cx / kTerrainPatches, cz / kTerrainPatches);
                                    for (u32 c = 0; c < 4; ++c)
                                    {
                                        const usize i = (usize{ (cz + (c >> 1)) % kTerrainPatches } * kTerrainPatches + (cx + (c & 1)) % kTerrainPatches) * 2;
                                        lo = (std::min)(lo, f->bounds[i]);
                                        hi = (std::max)(hi, f->bounds[i + 1]);
                                    }
                                }
                                if (t->bounds[usize{ p } * 2] != lo || t->bounds[usize{ p } * 2 + 1] != hi) bad |= 4u;
                            }
                        }
                    };
                    if (jobs) jobs->parallelFor(usize{ n } * n, 1, check); else check(0, usize{ n } * n);
                }
                const u32 b = bad.load();
                return b == 0 ? std::string() : std::format("{}: {}{}{}", when, b & 1u ? "neighbouring tiles disagree; " : "", b & 2u ? "a coarser level is wrong; " : "", b & 4u ? "a patch range is wrong" : "");
            };
            for (i32 i = 0; i < 4000; ++i)
            {
                const i32 x = (i * 7919) % kLast, z = (i * 104729) % kLast;
                if (std::abs(store->height(x * 0.5, z * 0.5) - static_cast<f32>(heightAt(x, z)) * kTerrainHeightStep) > 1e-3f) return "a decoded height differs from its source";
            }
            if (store->tile(0, 5, 9)->splat[usize{ 41 } * kTerrainSplatSide + 18] != splatAt(5 * 128 + 17, 9 * 128 + 40)) return "a decoded layer weight differs from its source";
            if (error = verify("fresh world"); !error.empty()) return error;

            // Sculpt across a corner of four level 3 tiles, at the world's edge, and paint.
            const auto bump = [](i32 x0, i32 z0, u32 w, u32 h, std::vector<i32>& v) {
                for (u32 j = 0; j < h; ++j)
                    for (u32 i = 0; i < w; ++i) v[usize{ j } * w + i] += 700 + static_cast<i32>((x0 + static_cast<i32>(i)) % 9) * 40 - static_cast<i32>((z0 + static_cast<i32>(j)) % 5) * 30;
            };
            store->editHeights(2020, 2031, 2101, 2077, bump);
            store->editHeights(-5, 1000, 33, 1040, bump);
            store->editSplat(1000, 1000, 1050, 1030, [](i32, i32, u32, u32, std::vector<u32>& v) { for (u32& s : v) s = (s & 0xFF000000u) | 0x00070BF0u; });
            if (error = verify("sculpted"); !error.empty()) return error;
            const std::vector<i32> sculpted = store->tile(2, 1, 1)->heights;
            const std::vector<u32> painted = store->tile(1, 3, 3)->splat;
            if (!store->saveEdits(edits, error)) return error;
            const auto again = TerrainStore::open(file, 42);
            if (!again->loadEdits(edits, error)) return error;
            if (again->tile(2, 1, 1)->heights != sculpted || again->tile(1, 3, 3)->splat != painted) return "sculpted tiles do not read back";

            // T26.10: a hole across a corner of four tiles of level 0, and one that is filled again.
            {
                if (store->anyHoles() || store->hole(700.0, 333.0)) return "a hole nobody made";
                const auto dig = [&](f64 x, f64 z, f64 r, bool open) {
                    const i32 reach = static_cast<i32>(r * 2.0) + 9, cx = static_cast<i32>(x * 2.0), cz = static_cast<i32>(z * 2.0);
                    store->editHoles(cx - reach, cz - reach, cx + reach, cz + reach, [&](i32 x0, i32 z0, u32 w, u32 h, std::vector<i8>& v) {
                        for (u32 j = 0; j < h; ++j)
                            for (u32 i = 0; i < w; ++i)
                            {
                                const f64 d = (r - std::hypot((x0 + static_cast<i32>(i)) * 0.5 - x, (z0 + static_cast<i32>(j)) * 0.5 - z)) / kTerrainHoleStep;
                                const i8 s = static_cast<i8>(std::clamp(d, -127.0, 127.0));
                                i8& o = v[usize{ j } * w + i];
                                o = open ? (std::max)(o, s) : (std::min)(o, static_cast<i8>(-s));
                            }
                    });
                };
                dig(640.0, 384.0, 5.0, true);
                dig(900.0, 900.0, 3.0, true);
                dig(900.0, 900.0, 5.0, false);
                const auto test = [&](TerrainStore& s) -> std::string {
                    f64 off = 0.0;
                    for (i32 i = 0; i < 360; i += 5)  // the edge is a circle, on all four tiles
                    {
                        const f64 c = std::cos(i * 0.0174533), n = std::sin(i * 0.0174533);
                        f64 lo = 0.0, hi = 9.0;
                        for (i32 k = 0; k < 24; ++k) { const f64 m = 0.5 * (lo + hi); (s.hole(640.0 + c * m, 384.0 + n * m) ? lo : hi) = m; }
                        off = (std::max)(off, std::abs(lo - 5.0));
                    }
                    if (off > 0.05) return std::format("the edge of a hole is off by {:.3f} m", off);
                    if (s.hole(900.0, 900.0) || !s.tile(0, 7, 7)->holes.empty()) return "a filled hole is still open";
                    if (s.tile(0, 4, 2)->holes.empty() || s.tile(0, 5, 3)->holes.empty() || s.tile(0, 4, 2)->holes[usize{ 257 } * kTerrainSide + 257] != 127) return "a hole does not reach all of its tiles";
                    if (s.tile(1, 2, 1)->holes.empty()) return "a coarser level does not know the hole";
                    const f64 over[3] = { 641.0, s.height(641.0, 384.0) + 20.0, 384.0 }, below[3] = { 641.0, over[1] - 30.0, 384.0 }, beside[3] = { 660.0, s.height(660.0, 384.0) - 6.0, 384.0 };
                    const f32 dn[3] = { 0, -1, 0 }, up[3] = { 0, 1, 0 };
                    f32 d = 0.0f;
                    if (s.raycast(over, dn, 60.0f, d)) return "a ray does not go through a hole";
                    if (s.raycast(below, up, 60.0f, d)) return "a ray does not come up through a hole";
                    if (!s.raycast(beside, up, 60.0f, d) || std::abs(d - 6.0f) > 0.05f) return "a ray from a cave passes the ground above it";
                    const f32 rise[3] = { 0.9f, 0.43589f, 0.0f };
                    const f64 cave[3] = { 641.0, s.height(641.0, 384.0) - 4.0, 384.0 };
                    if (!s.raycast(cave, rise, 60.0f, d)) return "a ray leaves a cave through its ceiling";
                    return {};
                };
                if (error = verify("with holes"); !error.empty()) return error;
                if (error = test(*store); !error.empty()) return error;
                if (!store->saveEdits(edits, error)) return error;
                const auto third = TerrainStore::open(file, 42);
                if (!third->loadEdits(edits, error)) return error;
                if (!third->anyHoles()) return "saved holes are gone";
                if (error = test(*third); !error.empty()) return "read back: " + error;
                if (error = test(*store); !error.empty()) return "after saving: " + error;
                dig(640.0, 384.0, 9.0, false);
                if (store->anyHoles() || store->hole(640.0, 384.0)) return "the last hole is filled and still there";
            }

            // A ray down and a flat one.
            const f64 o[3] = { 700.25, 900.0, 333.25 };
            const f32 down[3] = { 0.0f, -1.0f, 0.0f };
            f32 t = 0.0f;
            if (!store->raycast(o, down, 2000.0f, t) || std::abs(900.0f - t - store->height(700.25, 333.25)) > 0.05f) return "a ray misses the ground";
            return {};
        };
        const std::string result = run();
        std::error_code ec;
        std::filesystem::remove(file, ec);
        std::filesystem::remove(edits, ec);
        std::filesystem::remove(dir, ec);  // only when empty
        return result;
    }
}
