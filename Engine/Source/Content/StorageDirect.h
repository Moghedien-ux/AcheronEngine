#pragma once
// One read of a file as DirectStorage requests (T15.2); shared by AsyncFileReader and readStored().

#include <Acheron/Content/Storage.h>
#include <Acheron/Gfx/GfxCommon.h>
#include <dstorage.h>

namespace acheron::content
{
    struct DirectFile
    {
        gfx::ComPtr<IDStorageFile> file;
        std::shared_ptr<const BlockTable> table;  // null = plain
        u64 size{ 0 };                            // uncompressed
        [[nodiscard]] bool open(const std::filesystem::path& path);
        [[nodiscard]] bool holds(u64 offset, u64 bytes) const noexcept { return offset <= size && bytes <= size - offset; }
    };

    struct DirectRead
    {
        // The first and the last block may be wanted only in part: they are unpacked aside.
        struct Edge
        {
            std::vector<u8> block;
            u32 from{ 0 }, bytes{ 0 };
            u64 to{ 0 };
        };
        Edge edges[2];
        u32 edgeCount{ 0 };
        u64 diskBytes{ 0 };

        void enqueue(IDStorageQueue& queue, const DirectFile& f, u64 offset, u64 size, u8* out);  // not submitted
        void finish(u8* out) const;  // once the requests are done
    };
}
