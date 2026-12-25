#include <Acheron/Content/Storage.h>
#include <Acheron/Content/AsyncFileReader.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include "StorageDirect.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace acheron::content
{
    namespace
    {
        using gfx::ComPtr;

        constexpr u32 kBlockMagic   = 0x42484341u;  // "ACHB"
        constexpr u32 kBlockVersion = 1;

        struct BlockHeader
        {
            u32 magic{ kBlockMagic };
            u32 version{ kBlockVersion };
            u32 blockBytes{ kStorageBlock };
            u32 blocks{ 0 };
            u64 size{ 0 };
            u64 table{ 0 };
        };

        struct Library
        {
            ComPtr<IDStorageFactory> factory;
            decltype(&DStorageCreateCompressionCodec) createCodec{ nullptr };

            Library()
            {
                const HMODULE dll = LoadLibraryExW(L"dstorage.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
                if (!dll)
                {
                    ACH_LOG_INFO("Storage", "dstorage.dll is not next to the program: files are read without DirectStorage.");
                    return;
                }
                const auto entry = [&]<typename F>(F& f, const char* name) { f = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(dll, name))); return f != nullptr; };
                decltype(&DStorageSetConfiguration1) configure = nullptr;
                decltype(&DStorageGetFactory) getFactory = nullptr;
                if (!entry(configure, "DStorageSetConfiguration1") || !entry(getFactory, "DStorageGetFactory") || !entry(createCodec, "DStorageCreateCompressionCodec"))
                {
                    ACH_LOG_WARN("Storage", "dstorage.dll is of another version: files are read without DirectStorage.");
                    createCodec = nullptr;
                    return;
                }
                // Blocks are unpacked on the CPU: the GPU is what a frame waits for in this engine, and the data ends in
                // the streamers' own staging memory anyway.
                DSTORAGE_CONFIGURATION1 c{};
                c.NumBuiltInCpuDecompressionThreads = static_cast<INT32>(std::clamp(std::thread::hardware_concurrency() / 4u, 2u, 4u));
                c.DisableTelemetry        = TRUE;
                c.DisableGpuDecompression = TRUE;
                (void)configure(&c);
                if (const HRESULT hr = getFactory(IID_PPV_ARGS(&factory)); FAILED(hr))
                {
                    ACH_LOG_WARN("Storage", "DirectStorage did not start ({:#x}): files are read without it.", static_cast<u32>(hr));
                    factory = nullptr;
                }
            }
        };

        // Never unloaded: threads of the library may outlive every static of ours.
        Library& library()
        {
            static Library* l = new Library;
            return *l;
        }

        IDStorageCompressionCodec* codec()
        {
            thread_local ComPtr<IDStorageCompressionCodec> c;  // one per thread: a codec is not thread safe
            if (!c && library().createCodec) (void)library().createCodec(DSTORAGE_COMPRESSION_FORMAT_GDEFLATE, 1, IID_PPV_ARGS(&c));
            return c.Get();
        }

        bool readAt(std::ifstream& f, u64 offset, void* dst, u64 size)
        {
            f.clear();
            f.seekg(static_cast<std::streamoff>(offset));
            return static_cast<bool>(f.read(static_cast<char*>(dst), static_cast<std::streamsize>(size)));
        }

        std::shared_ptr<const BlockTable> readTable(std::ifstream& f, bool& damaged)
        {
            damaged = false;
            f.seekg(0, std::ios::end);
            const u64 fileSize = static_cast<u64>(f.tellg());
            BlockHeader h{};
            if (fileSize < sizeof(h) || !readAt(f, 0, &h, sizeof(h)) || h.magic != kBlockMagic) return nullptr;
            damaged = true;
            const u64 tableBytes = (u64{ h.blocks } + 1) * sizeof(u64);
            if (h.version != kBlockVersion || h.blockBytes != kStorageBlock || h.blocks != (h.size + kStorageBlock - 1) / kStorageBlock ||
                h.table > fileSize || tableBytes > fileSize - h.table) return nullptr;
            auto t = std::make_shared<BlockTable>();
            t->size = h.size;
            t->start.resize(usize{ h.blocks } + 1);
            if (!readAt(f, h.table, t->start.data(), tableBytes) || t->start[0] < sizeof(h) || t->start.back() > h.table) return nullptr;
            for (u64 b = 0; b < h.blocks; ++b)
                if (t->start[b + 1] <= t->start[b] || t->start[b + 1] - t->start[b] > t->bytes(b)) return nullptr;
            damaged = false;
            return t;
        }

        struct KnownTable
        {
            std::filesystem::file_time_type time{};
            u64 fileSize{ 0 };
            std::shared_ptr<const BlockTable> table;
        };
        std::mutex g_tableMutex;
        std::unordered_map<std::wstring, KnownTable> g_tables;  // block files only
    }

    bool storageAvailable() { return library().factory && library().createCodec; }
    IDStorageFactory* storageFactory() { return library().factory.Get(); }

    std::shared_ptr<const BlockTable> blockTable(const std::filesystem::path& file, bool* damaged)
    {
        if (damaged) *damaged = false;
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(file, ec);
        const u64 fileSize = ec ? 0 : std::filesystem::file_size(file, ec);
        {
            std::scoped_lock lock(g_tableMutex);
            if (const auto it = g_tables.find(file.native()); !ec && it != g_tables.end() && it->second.time == time && it->second.fileSize == fileSize) return it->second.table;
        }
        std::ifstream f(file, std::ios::binary);
        bool bad = !f;
        std::shared_ptr<const BlockTable> t = f ? readTable(f, bad) : nullptr;
        if (damaged) *damaged = bad;
        std::scoped_lock lock(g_tableMutex);
        if (t) g_tables[file.native()] = { time, fileSize, t };
        else g_tables.erase(file.native());
        return t;
    }

    bool DirectFile::open(const std::filesystem::path& path)
    {
        bool damaged = false;
        table = blockTable(path, &damaged);
        BY_HANDLE_FILE_INFORMATION info{};
        if (damaged || !storageFactory() || FAILED(storageFactory()->OpenFile(path.c_str(), IID_PPV_ARGS(&file))) || FAILED(file->GetFileInformation(&info))) return false;
        size = table ? table->size : (u64{ info.nFileSizeHigh } << 32) | info.nFileSizeLow;
        return true;
    }

    void DirectRead::enqueue(IDStorageQueue& queue, const DirectFile& f, u64 offset, u64 size, u8* out)
    {
        DSTORAGE_REQUEST q{};
        q.Options.SourceType      = DSTORAGE_REQUEST_SOURCE_FILE;
        q.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_MEMORY;
        q.Source.File.Source      = f.file.Get();
        const auto add = [&](u64 from, u32 stored, void* dst, u32 bytes, bool packed) {
            q.Options.CompressionFormat = packed ? DSTORAGE_COMPRESSION_FORMAT_GDEFLATE : DSTORAGE_COMPRESSION_FORMAT_NONE;
            q.Source.File.Offset        = from;
            q.Source.File.Size          = stored;
            q.Destination.Memory.Buffer = dst;
            q.Destination.Memory.Size   = bytes;
            q.UncompressedSize          = bytes;
            diskBytes += stored;
            queue.EnqueueRequest(&q);
        };
        if (!f.table)
        {
            constexpr u64 kPiece = 4u << 20;
            for (u64 at = 0; at < size; at += kPiece)
            {
                const u32 n = static_cast<u32>((std::min)(kPiece, size - at));
                add(offset + at, n, out + at, n, false);
            }
            return;
        }
        const BlockTable& t = *f.table;
        for (u64 b = offset / kStorageBlock; b <= (offset + size - 1) / kStorageBlock; ++b)
        {
            const u64 begin = b * kStorageBlock, from = (std::max)(offset, begin), to = (std::min)(offset + size, begin + t.bytes(b));
            const u32 want = static_cast<u32>(to - from);
            if (!t.compressed(b)) add(t.start[b] + (from - begin), want, out + (from - offset), want, false);
            else if (want == t.bytes(b)) add(t.start[b], t.stored(b), out + (from - offset), want, true);
            else
            {
                Edge& e = edges[edgeCount++];
                e.block.resize(t.bytes(b));
                e.from  = static_cast<u32>(from - begin);
                e.to    = from - offset;
                e.bytes = want;
                add(t.start[b], t.stored(b), e.block.data(), t.bytes(b), true);
            }
        }
    }

    void DirectRead::finish(u8* out) const
    {
        for (u32 i = 0; i < edgeCount; ++i) std::memcpy(out + edges[i].to, edges[i].block.data() + edges[i].from, edges[i].bytes);
    }

    namespace
    {
        // Large packed reads that somebody waits for: DirectStorage unpacks the blocks on several threads.
        struct WaitingReader
        {
            std::mutex mutex;
            ComPtr<IDStorageQueue1> queue;
            ComPtr<IDStorageStatusArray> status;
            HANDLE done{ CreateEventW(nullptr, FALSE, FALSE, nullptr) };

            bool read(const std::filesystem::path& p, const std::shared_ptr<const BlockTable>& table, u64 offset, u64 size, u8* out)
            {
                std::scoped_lock lock(mutex);
                if (!queue)
                {
                    DSTORAGE_QUEUE_DESC d{};
                    d.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
                    d.Capacity   = DSTORAGE_MAX_QUEUE_CAPACITY;
                    d.Priority   = DSTORAGE_PRIORITY_NORMAL;
                    d.Name       = "Acheron waiting reads";
                    if (!done || FAILED(storageFactory()->CreateStatusArray(1, "Acheron waiting reads", IID_PPV_ARGS(&status))) || FAILED(storageFactory()->CreateQueue(&d, IID_PPV_ARGS(&queue)))) return false;
                }
                DirectFile f;
                if (!f.open(p) || f.table != table) return false;
                DirectRead r;
                r.enqueue(*queue.Get(), f, offset, size, out);
                queue->EnqueueStatus(status.Get(), 0);
                queue->EnqueueSetEvent(done);
                queue->Submit();
                WaitForSingleObject(done, INFINITE);
                if (FAILED(status->GetHResult(0))) return false;
                r.finish(out);
                return true;
            }
        };
    }

    u64 storedFileSize(const std::filesystem::path& file)
    {
        bool damaged = false;
        if (const auto t = blockTable(file, &damaged)) return t->size;
        std::error_code ec;
        const u64 size = damaged ? 0 : std::filesystem::file_size(file, ec);
        return ec ? 0 : size;
    }

    bool readStored(const std::filesystem::path& file, u64 offset, u64 size, void* dst)
    {
        bool damaged = false;
        const auto t = blockTable(file, &damaged);
        if (damaged) return false;
        std::ifstream f(file, std::ios::binary);
        if (!f) return false;
        if (size == 0) return true;
        if (!t) return readAt(f, offset, dst, size);
        if (offset > t->size || size > t->size - offset) return false;

        if (size >= 8 * kStorageBlock && storageFactory())
        {
            static WaitingReader* reader = new WaitingReader;  // like the library: never taken down
            if (reader->read(file, t, offset, size, static_cast<u8*>(dst))) return true;
        }

        // The compressed blocks in one read of up to 4 MiB, then unpacked one after the other.
        u8* out = static_cast<u8*>(dst);
        std::vector<u8> packed, scratch;
        const u64 last = (offset + size - 1) / kStorageBlock;
        for (u64 b = offset / kStorageBlock; b <= last;)
        {
            u64 e = b + 1;
            while (e <= last && t->start[e + 1] - t->start[b] <= (4u << 20)) ++e;
            packed.resize(t->start[e] - t->start[b]);
            if (!readAt(f, t->start[b], packed.data(), packed.size())) return false;
            for (const u64 base = t->start[b]; b < e; ++b)
            {
                const u8* src = packed.data() + (t->start[b] - base);
                const u64 begin = b * kStorageBlock, from = (std::max)(offset, begin), to = (std::min)(offset + size, begin + t->bytes(b));
                const bool whole = to - from == t->bytes(b);
                if (t->compressed(b))
                {
                    if (!codec()) return false;
                    if (!whole) scratch.resize(kStorageBlock);
                    usize n = 0;
                    if (FAILED(codec()->DecompressBuffer(src, t->stored(b), whole ? out + (from - offset) : scratch.data(), t->bytes(b), &n)) || n != t->bytes(b)) return false;
                    if (whole) continue;
                    src = scratch.data();
                }
                std::memcpy(out + (from - offset), src + (from - begin), to - from);
            }
        }
        return true;
    }

    bool compressFile(const std::filesystem::path& plain, const std::filesystem::path& out, JobSystem* jobs, CompressStats& stats, std::string& error)
    {
        const auto t0 = std::chrono::steady_clock::now();
        stats = {};
        std::ifstream in(plain, std::ios::binary | std::ios::ate);
        if (!in || !storageAvailable()) { error = in ? "DirectStorage is not there" : std::format("cannot read '{}'", plain.string()); return false; }
        BlockHeader h{};
        h.size   = static_cast<u64>(in.tellg());
        h.blocks = static_cast<u32>((h.size + kStorageBlock - 1) / kStorageBlock);
        std::ofstream f(out, std::ios::binary | std::ios::trunc);
        if (!f) { error = std::format("cannot write '{}'", out.string()); return false; }
        f.write(reinterpret_cast<const char*>(&h), sizeof(h));

        BlockTable t;
        t.size = h.size;
        t.start.reserve(usize{ h.blocks } + 1);
        t.start.push_back(sizeof(h));
        constexpr u32 kAtOnce = 256;  // 16 MiB
        std::vector<u8> source(usize{ kAtOnce } * kStorageBlock);
        std::vector<std::vector<u8>> packed(kAtOnce);
        for (u64 first = 0; first < h.blocks; first += kAtOnce)
        {
            const u32 n = static_cast<u32>((std::min<u64>)(kAtOnce, h.blocks - first));
            if (!readAt(in, first * kStorageBlock, source.data(), (std::min<u64>)(u64{ n } * kStorageBlock, h.size - first * kStorageBlock))) { error = "read failed"; return false; }
            const auto pack = [&](usize b, usize e) {
                for (usize i = b; i < e; ++i)
                {
                    const u8* src = source.data() + i * kStorageBlock;
                    const u32 bytes = t.bytes(first + i);
                    usize size = 0;
                    if (codec())
                    {
                        packed[i].resize(codec()->CompressBufferBound(bytes));
                        if (FAILED(codec()->CompressBuffer(src, bytes, DSTORAGE_COMPRESSION_BEST_RATIO, packed[i].data(), packed[i].size(), &size))) size = 0;
                    }
                    // Blocks that hardly shrink stay as they are and cost nothing to read.
                    if (size == 0 || size > bytes - bytes / 16) packed[i].assign(src, src + bytes);
                    else packed[i].resize(size);
                }
            };
            if (jobs) jobs->parallelFor(n, 4, pack); else pack(0, n);
            for (u32 i = 0; i < n; ++i)
            {
                f.write(reinterpret_cast<const char*>(packed[i].data()), static_cast<std::streamsize>(packed[i].size()));
                t.start.push_back(t.start.back() + packed[i].size());
            }
        }
        h.table = t.start.back();
        f.write(reinterpret_cast<const char*>(t.start.data()), static_cast<std::streamsize>(t.start.size() * sizeof(u64)));
        stats.bytesOut = static_cast<u64>(f.tellp());
        f.seekp(0);
        f.write(reinterpret_cast<const char*>(&h), sizeof(h));
        f.flush();
        if (!f) { error = "write failed"; return false; }
        stats.bytesIn = h.size;
        stats.ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return true;
    }

    u32 steadyMs() noexcept
    {
        static const auto start = std::chrono::steady_clock::now();
        return 1u + static_cast<u32>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    }

    void LatencyHistogram::add(f32 ms) noexcept
    {
        ++count[static_cast<usize>(std::clamp(ms, 0.0f, static_cast<f32>(count.size() - 1)))];
        ++total;
        sum += ms;
        worst = (std::max)(worst, ms);
    }

    f32 LatencyHistogram::percentile(f32 share) const noexcept
    {
        const u64 wanted = static_cast<u64>(std::ceil(static_cast<f64>(share) * static_cast<f64>(total)));
        u64 seen = 0;
        for (usize i = 0; i < count.size(); ++i)
            if ((seen += count[i]) >= wanted && total > 0) return (std::min)(static_cast<f32>(i + 1), worst);
        return worst;
    }

    // =================================================================================
    // Self-test
    // =================================================================================
    std::string checkStorage(JobSystem* jobs)
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / std::format("acheron_storage_{}", GetCurrentProcessId());
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const std::filesystem::path plain = dir / "plain.bin", blocks = dir / "blocks.bin", cut = dir / "cut.bin";

        // Text-like, random and empty stretches, and an end in the middle of a block.
        std::vector<u8> data(kStorageBlock * 37 + 12345);
        u32 rng = 12345;
        for (usize i = 0; i < data.size(); ++i)
        {
            rng = rng * 1664525u + 1013904223u;
            const u32 kind = static_cast<u32>(i / (kStorageBlock * 3)) % 3;
            data[i] = kind == 0 ? static_cast<u8>("the quick brown fox "[(i + (rng >> 30)) % 20]) : kind == 1 ? static_cast<u8>(rng >> 24) : u8{ 0 };
        }
        const auto run = [&]() -> std::string {
            { std::ofstream f(plain, std::ios::binary); f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size())); if (!f) return "could not write a file"; }
            std::vector<std::filesystem::path> files{ plain };
            if (storageAvailable())
            {
                CompressStats st;
                std::string error;
                if (!compressFile(plain, blocks, jobs, st, error)) return error;
                const auto t = blockTable(blocks);
                if (!t || t->size != data.size()) return "the block table is wrong";
                if (st.bytesOut >= data.size() * 6 / 10) return std::format("{} bytes became {}", st.bytesIn, st.bytesOut);
                if (t->compressed(4) || !t->compressed(0)) return "random blocks must stay plain and text must shrink";
                files.push_back(blocks);
                // A file that was cut off is refused.
                std::filesystem::copy_file(blocks, cut, std::filesystem::copy_options::overwrite_existing, ec);
                std::filesystem::resize_file(cut, st.bytesOut - 9, ec);
                bool damaged = false;
                if (blockTable(cut, &damaged) || !damaged) return "a cut file was accepted";
            }
            struct Range { u64 offset; u32 size; };
            std::vector<Range> ranges{ { 0, 16 }, { 0, kStorageBlock }, { kStorageBlock - 7, 14 }, { 5, kStorageBlock * 5 }, { data.size() - 100, 100 }, { 0, static_cast<u32>(data.size()) } };
            for (u32 i = 0; i < 300; ++i)
            {
                rng = rng * 1664525u + 1013904223u;
                const u64 offset = rng % data.size();
                rng = rng * 1664525u + 1013904223u;
                ranges.push_back({ offset, static_cast<u32>((std::min<u64>)(1 + rng % (kStorageBlock * 3), data.size() - offset)) });
            }
            for (const auto& file : files)
            {
                std::vector<u8> got;
                for (const Range& r : ranges)
                {
                    got.assign(r.size, 0xCD);
                    if (!readStored(file, r.offset, r.size, got.data()) || std::memcmp(got.data(), data.data() + r.offset, r.size) != 0)
                        return std::format("{}: {} bytes at {} came back wrong", file.filename().string(), r.size, r.offset);
                }
                got.resize(64);
                if (readStored(file, data.size() - 10, 64, got.data())) return "a read past the end was accepted";
                for (const bool direct : { false, true })
                {
                    AsyncFileReader io;
                    io.setDirect(direct);
                    const u32 a = io.openChannel(), b = io.openChannel();
                    for (usize i = 0; i < ranges.size(); ++i) io.request(i & 1 ? b : a, i, file, ranges[i].offset, ranges[i].size);
                    io.request(a, ranges.size(), file, data.size() - 10, 64);        // past the end
                    io.request(b, ranges.size(), dir / "missing.bin", 0, 64);
                    usize done = 0;
                    std::vector<u8> seen(ranges.size(), 0);
                    const auto begin = std::chrono::steady_clock::now();
                    while (done < ranges.size() + 2)
                    {
                        AsyncFileReader::Result r;
                        const bool fromA = io.poll(a, r);
                        if (!fromA && !io.poll(b, r))
                        {
                            if (std::chrono::steady_clock::now() - begin > std::chrono::seconds(20)) return std::format("only {} of {} reads came back", done, ranges.size() + 2);
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                            continue;
                        }
                        ++done;
                        if (r.user == ranges.size())
                        {
                            if (r.ok) return "a read that can't work was reported as fine";
                            continue;
                        }
                        const Range& want = ranges[r.user];
                        if (seen[r.user]++ || (r.user & 1) == (fromA ? 1u : 0u)) return "a read came back twice or to the wrong client";
                        if (!r.ok || r.data.size() != want.size || std::memcmp(r.data.data(), data.data() + want.offset, want.size) != 0)
                            return std::format("{} ({}): {} bytes at {} came back wrong", file.filename().string(), direct ? "DirectStorage" : "thread", want.size, want.offset);
                    }
                    if (direct && storageAvailable() && io.stats().directReads < ranges.size()) return std::format("DirectStorage served only {} of {} reads", io.stats().directReads, ranges.size());
                }
            }
            return {};
        };
        const std::string error = run();
        for (const auto& f : { plain, blocks, cut }) std::filesystem::remove(f, ec);
        std::filesystem::remove(dir, ec);
        return error;
    }
}
