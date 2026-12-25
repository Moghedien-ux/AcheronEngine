#pragma once
// How cooked content lies on disk and gets into memory (T15.2).
//
// A block file is any file cut into 64 KiB blocks that are compressed one by one (GDeflate), with a table of where each
// block starts. Offsets everywhere in the engine stay offsets of the uncompressed file: only the functions here and
// AsyncFileReader know the difference. Plain files read the same way.
//
// Compression and the fast reads come from Microsoft DirectStorage (External/DirectStorage), loaded at run time. Without
// its DLLs plain files still work, and packages are written uncompressed.

#include <Acheron/Core/Types.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct IDStorageFactory;

namespace acheron { class JobSystem; }

namespace acheron::content
{
    inline constexpr u32 kStorageBlock = 64 * 1024;

    struct BlockTable
    {
        u64 size{ 0 };           // of the uncompressed file
        std::vector<u64> start;  // where each block begins in the file; one more marks the end of the last
        [[nodiscard]] u32 bytes(u64 block) const noexcept { return static_cast<u32>((std::min<u64>)(kStorageBlock, size - block * kStorageBlock)); }
        [[nodiscard]] u32 stored(u64 block) const noexcept { return static_cast<u32>(start[block + 1] - start[block]); }
        [[nodiscard]] bool compressed(u64 block) const noexcept { return stored(block) != bytes(block); }
    };

    [[nodiscard]] bool storageAvailable();
    [[nodiscard]] IDStorageFactory* storageFactory();  // null without the DLLs

    // Null for a plain file, or one that can't be read (`damaged` tells which).
    [[nodiscard]] std::shared_ptr<const BlockTable> blockTable(const std::filesystem::path& file, bool* damaged = nullptr);
    [[nodiscard]] u64 storedFileSize(const std::filesystem::path& file);  // uncompressed; 0 = can't be read
    bool readStored(const std::filesystem::path& file, u64 offset, u64 size, void* dst);

    struct CompressStats
    {
        u64 bytesIn{ 0 }, bytesOut{ 0 };
        f64 ms{ 0 };
    };
    bool compressFile(const std::filesystem::path& plain, const std::filesystem::path& out, JobSystem* jobs, CompressStats& stats, std::string& error);

    [[nodiscard]] u32 steadyMs() noexcept;  // never 0

    // How long things took, in steps of 1 ms.
    struct LatencyHistogram
    {
        std::array<u32, 1024> count{};
        u64 total{ 0 };
        f64 sum{ 0 };
        f32 worst{ 0 };
        void add(f32 ms) noexcept;
        [[nodiscard]] f32 mean() const noexcept { return total ? static_cast<f32>(sum / static_cast<f64>(total)) : 0.0f; }
        [[nodiscard]] f32 percentile(f32 share) const noexcept;  // 0.95 = 95 of 100 took at most this long
    };

    [[nodiscard]] std::string checkStorage(JobSystem* jobs);  // self-test, empty = passed
}
